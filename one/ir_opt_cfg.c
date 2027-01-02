/*
 * ir_opt_cfg.c: general memory optimization and CFG simplification passes for
 * canonical IR.
 *
 * Pure C23, zero hardcoded symbols, ownership- and trap-order-preserving:
 *   1. Alias-safe Global RLE (optimistic must-available fixed point across
 *      dominators, diamonds, and loops, guarded by dominance and convergence).
 *   2. Backward-liveness / post-dominator DSE on provably non-escaping trivial
 *      alloc_stack slots (never removes observable writes to params, globals,
 *      or heap objects).
 *   3. TempRValueElimination for copy_addr temporaries (both trivial and
 *      immediately-consumed non-trivial copy_addr [take] to [init]).
 *   4. SimplifyCFG: empty trampolines (incl. param permutation/constant args),
 *      constant/same-target cond_br and switch_value folding, linear block
 *      merging, diamond -> select_enum / branchless select, and common-op
 *      hoisting/sinking.
 *   5. General JumpThreading: single-use-safe correlated predicate threading
 *      across join blocks and dominating branch edges.
 */
#include "ir_opt_cfg.h"
#include "dcl_image.h"
#include "ir_effects.h"
#include "ir_pass.h"
#include "tl.h"

#include <stdio.h>
#include <string.h>

/* ---- Tunable caps to keep compile time linear/bounded ---- */

enum {
    CFG_MAX_PATH = 8,
    CFG_MAX_MEM_KEYS = 256,
    CFG_MAX_FP_ITERS = 16,
    CFG_MAX_THREAD_INSTS = 8,
    CFG_MAX_OPT_ROUNDS = 8,
};

/* ---- Common utilities ---- */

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

static bool is_i1_ty(const Ty *ty) {
    uint32_t bits = 0;
    return scalar_int_bits(ty, &bits) && bits == 1u;
}

static bool get_int_const(const IrValue *v, uint64_t *val_out, uint32_t *bits_out) {
    if (!v || v->is_addr || v->own != IR_NONE || !v->def || v->def->op != IR_INTEGER_LITERAL_OP)
        return false;
    uint32_t bits = 0;
    if (!scalar_int_bits(v->ty, &bits)) return false;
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
    if (val_out) *val_out = val & mask;
    if (bits_out) *bits_out = bits;
    return true;
}

static bool is_swift_bool_ty(const Ty *ty) {
    if (!ty || !ty_is(ty, TY_NOMINAL)) return false;
    const Dcl *d = ty_decl(ty);
    return d && d->kind == DCL_STRUCT && d->parent &&
           sv_eq_cstr(d->parent->name, "Swift") && sv_eq_cstr(d->name, "Bool");
}

static bool sv_same_sv(StrView a, StrView b) {
    return a.len == b.len && (!a.len || memcmp(a.ptr, b.ptr, a.len) == 0);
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

static IrValue *emit_builtin_1(IrFunc *f, IrInst *before, const char *name,
                               IrValue *a, const Ty *res_ty) {
    StrView text = arena_copy_sv(f->module->cx->arena, sv_from_cstr(name));
    IrValue *ops[1] = {a};
    IrInst *ins = ir_insert_before(before, IR_BUILTIN_OP, ops, 1,
                                   &(IrAttrs){.text = text}, &res_ty, 1);
    return ins && ins->result_count == 1 ? ins->results[0] : NULL;
}

static IrValue *emit_builtin_2(IrFunc *f, IrInst *before, const char *name,
                               IrValue *a, IrValue *b, const Ty *res_ty) {
    StrView text = arena_copy_sv(f->module->cx->arena, sv_from_cstr(name));
    IrValue *ops[2] = {a, b};
    IrInst *ins = ir_insert_before(before, IR_BUILTIN_OP, ops, 2,
                                   &(IrAttrs){.text = text}, &res_ty, 1);
    return ins && ins->result_count == 1 ? ins->results[0] : NULL;
}

static bool *build_pinned_values(const IrFunc *f, Arena *arena) {
    bool *pinned = ONE_NEW_N(arena, bool, f->value_count ? f->value_count : 1);
    for (uint32_t s = 0; s < f->scopes.count; s++) {
        const IrValue *v = f->scopes.items[s]->value;
        if (v && v->id < f->value_count) pinned[v->id] = true;
    }
    return pinned;
}

static bool *build_pinned_blocks(const IrFunc *f, Arena *arena) {
    bool *pinned = ONE_NEW_N(arena, bool, f->block_count ? f->block_count : 1);
    for (uint32_t s = 0; s < f->scopes.count; s++) {
        const IrValue *v = f->scopes.items[s]->value;
        const IrBlock *b = v ? (v->def ? v->def->block : v->block) : NULL;
        if (b && b->id < f->block_count) pinned[b->id] = true;
    }
    return pinned;
}

static bool same_edge_args(const IrInst *term, const IrSucc *a, const IrSucc *b) {
    if (a->block != b->block || a->count != b->count) return false;
    for (uint32_t k = 0; k < a->count; k++) {
        if (term->operands[a->first + k] != term->operands[b->first + k]) return false;
    }
    return true;
}

static bool value_dominates(const IrDom *dom, const IrValue *v, const IrInst *at) {
    if (!v || !at || !at->block) return false;
    const IrBlock *vb = v->def ? v->def->block : v->block;
    if (!vb) return false;
    if (vb != at->block) return ir_dominates(dom, vb, at->block);
    if (!v->def) return true; /* block parameter of at->block dominates all insts */
    for (const IrInst *cur = v->def->next; cur; cur = cur->next) {
        if (cur == at) return true;
    }
    return false;
}

static bool value_dominates_block_entry(const IrDom *dom, const IrValue *v, const IrBlock *b) {
    if (!v || !b) return false;
    const IrBlock *vb = v->def ? v->def->block : v->block;
    if (!vb) return false;
    if (vb == b) return v->def == NULL;
    return ir_dominates(dom, vb, b);
}

static bool is_cfg_builtin_pure_no_trap(const IrInst *i) {
    if (!i || i->op != IR_BUILTIN_OP) return false;
    if (ir_may_call(i)) return false;
    StrView t = i->at.text;
    if (sv_starts_with_cstr(t, "add_") || sv_starts_with_cstr(t, "sub_") ||
        sv_starts_with_cstr(t, "mul_") || sv_starts_with_cstr(t, "and_") ||
        sv_starts_with_cstr(t, "or_") || sv_starts_with_cstr(t, "xor_") ||
        sv_starts_with_cstr(t, "shl_") || sv_starts_with_cstr(t, "lshr_") ||
        sv_starts_with_cstr(t, "ashr_") || sv_starts_with_cstr(t, "cmp_") ||
        sv_starts_with_cstr(t, "trunc_") || sv_starts_with_cstr(t, "sext_") ||
        sv_starts_with_cstr(t, "zext_") || sv_starts_with_cstr(t, "bitcast_") ||
        sv_starts_with_cstr(t, "truncOrBitCast_") || sv_starts_with_cstr(t, "sextOrBitCast_") ||
        sv_starts_with_cstr(t, "zextOrBitCast_") || sv_starts_with_cstr(t, "int_ctlz_") ||
        sv_starts_with_cstr(t, "int_cttz_") || sv_starts_with_cstr(t, "int_ctpop_") ||
        sv_starts_with_cstr(t, "int_bswap_") || sv_starts_with_cstr(t, "isNegative_") ||
        sv_starts_with_cstr(t, "sadd_with_overflow_") || sv_starts_with_cstr(t, "uadd_with_overflow_") ||
        sv_starts_with_cstr(t, "ssub_with_overflow_") || sv_starts_with_cstr(t, "usub_with_overflow_") ||
        sv_starts_with_cstr(t, "smul_with_overflow_") || sv_starts_with_cstr(t, "umul_with_overflow_")) {
        return true;
    }
    return false;
}

static bool is_pure_no_trap_inst(const IrInst *i) {
    if (!i || ir_may_call(i) || ir_may_suspend(i) || ir_may_yield(i)) return false;
    if (ir_op_info[i->op].flags & IR_OPF_TERM) return false;
    for (uint32_t r = 0; r < i->result_count; r++) {
        if (i->results[r]->own != IR_NONE) return false;
    }
    for (uint32_t n = 0; n < i->operand_count; n++) {
        if (i->operands[n]->own != IR_NONE) return false;
    }
    switch (i->op) {
    case IR_INTEGER_LITERAL_OP:
    case IR_FLOAT_LITERAL_OP:
    case IR_STRING_LITERAL_OP:
    case IR_METATYPE_OP:
    case IR_FUNCTION_REF_OP:
    case IR_STRUCT_OP:
    case IR_STRUCT_EXTRACT_OP:
    case IR_STRUCT_ELEMENT_ADDR_OP:
    case IR_TUPLE_OP:
    case IR_TUPLE_EXTRACT_OP:
    case IR_TUPLE_ELEMENT_ADDR_OP:
    case IR_DESTRUCTURE_STRUCT_OP:
    case IR_DESTRUCTURE_TUPLE_OP:
    case IR_ENUM_OP:
    case IR_SELECT_ENUM_OP:
    case IR_UNCHECKED_BITCAST_OP:
    case IR_VALUE_CAST_OP:
    case IR_UNCHECKED_ADDR_CAST_OP:
    case IR_INDEX_ADDR_OP:
    case IR_INDEX_RAW_POINTER_OP:
        return true;
    case IR_BUILTIN_OP:
        return is_cfg_builtin_pure_no_trap(i);
    default:
        return false;
    }
}

bool ir_opt_cfg_remove_unreachable(IrFunc *f, Arena *arena) {
    if (!f->blocks.count) return false;
    uint32_t reachable_count = 0;
    IrBlock *const *order = ir_order(f, arena, &reachable_count);
    if (reachable_count == f->blocks.count) return false;
    bool *keep = ONE_NEW_N(arena, bool, f->block_count ? f->block_count : 1);
    for (uint32_t k = 0; k < reachable_count; k++) {
        if (order[k]->id < f->block_count) keep[order[k]->id] = true;
    }
    bool changed = false;
    uint32_t write = 0;
    for (uint32_t b = 0; b < f->blocks.count; b++) {
        IrBlock *bb = f->blocks.items[b];
        if (keep[bb->id]) {
            f->blocks.items[write++] = bb;
            continue;
        }
        changed = true;
        /* Debug locations keep the value and its type, just as for a
         * removed instruction. Detach the definition so it has no location.
         * Keeping only the defining block could leave dangling edges. */
        for (uint32_t p = 0; p < bb->params.count; ++p)
            bb->params.items[p]->block = NULL;
        for (IrInst *i = bb->first; i; i = i->next) {
            for (uint32_t n = 0; n < i->operand_count; n++) {
                if (i->operands[n] && i->operands[n]->uses) i->operands[n]->uses--;
            }
            i->block = NULL;
        }
        bb->first = bb->last = NULL;
    }
    f->blocks.count = write;
    if (changed) ir_preds(f);
    return changed;
}

static void replace_term_with_br(IrFunc *f, IrInst *term, IrBlock *dest,
                                 IrValue *const *args, uint32_t arg_count) {
    Arena *perma = f->module->cx->arena;
    IrBlock *bb = term->block;
    SrcLoc loc = term->loc;
    const IrScope *scope = term->scope;
    IrValue **ops = arg_count ? ONE_NEW_N(perma, IrValue *, arg_count) : NULL;
    for (uint32_t k = 0; k < arg_count; k++) ops[k] = args[k];
    IrSucc br_succ = {.block = dest, .first = 0, .count = arg_count};
    IrAttrs at = {.succs = &br_succ, .succ_count = 1};
    ir_remove(term);
    IrB b = {.m = f->module, .f = f, .block = bb, .loc = loc, .scope = scope};
    (void)irb_inst(&b, IR_BR_OP, ops, arg_count, &at, NULL, 0);
}

static bool inst_same_attrs_and_ops(const IrInst *a, const IrInst *b) {
    if (a->op != b->op || a->operand_count != b->operand_count ||
        a->result_count != b->result_count) {
        return false;
    }
    if (a->at.ty != b->at.ty || a->at.ty2 != b->at.ty2 || a->at.decl != b->at.decl ||
        a->at.subs != b->at.subs || a->at.func != b->at.func || a->at.func2 != b->at.func2 ||
        a->at.global != b->at.global || a->at.sig != b->at.sig ||
        a->at.number != b->at.number || a->at.index != b->at.index ||
        a->at.flags != b->at.flags || a->at.case_count != b->at.case_count ||
        a->at.conf_count != b->at.conf_count || a->at.succ_count != b->at.succ_count) {
        return false;
    }
    if (a->at.text.len != b->at.text.len) return false;
    if (a->at.text.len && memcmp(a->at.text.ptr, b->at.text.ptr, a->at.text.len) != 0) return false;
    for (uint32_t n = 0; n < a->operand_count; n++) {
        if (a->operands[n] != b->operands[n]) return false;
    }
    for (uint32_t r = 0; r < a->result_count; r++) {
        if (a->results[r]->ty != b->results[r]->ty ||
            a->results[r]->is_addr != b->results[r]->is_addr ||
            a->results[r]->own != b->results[r]->own) {
            return false;
        }
    }
    for (uint32_t k = 0; k < a->at.case_count; k++) {
        if (a->at.cases[k].decl != b->at.cases[k].decl ||
            a->at.cases[k].number != b->at.cases[k].number ||
            a->at.cases[k].is_default != b->at.cases[k].is_default) {
            return false;
        }
    }
    return true;
}

static bool same_inst_kind_no_ops(const IrInst *a, const IrInst *b) {
    if (a->op != b->op || a->operand_count != b->operand_count ||
        a->result_count != b->result_count) {
        return false;
    }
    if (a->at.ty != b->at.ty || a->at.ty2 != b->at.ty2 || a->at.decl != b->at.decl ||
        a->at.subs != b->at.subs || a->at.func != b->at.func || a->at.func2 != b->at.func2 ||
        a->at.global != b->at.global || a->at.sig != b->at.sig ||
        a->at.number != b->at.number || a->at.index != b->at.index ||
        a->at.flags != b->at.flags || a->at.case_count != b->at.case_count ||
        a->at.conf_count != b->at.conf_count || a->at.succ_count != b->at.succ_count) {
        return false;
    }
    if (a->at.text.len != b->at.text.len) return false;
    if (a->at.text.len && memcmp(a->at.text.ptr, b->at.text.ptr, a->at.text.len) != 0) return false;
    return true;
}

/* ---- Dynamic value replacement collector ---- */

typedef struct ReplList {
    ONE_VEC(IrValue *) old_v;
    ONE_VEC(IrValue *) new_v;
} ReplList;

static void repl_add(Arena *arena, ReplList *rl, IrValue *old_v, IrValue *new_v) {
    if (!old_v || !new_v || old_v == new_v) return;
    *ONE_PUSH(arena, &rl->old_v) = old_v;
    *ONE_PUSH(arena, &rl->new_v) = new_v;
}

static bool repl_apply(IrFunc *f, Arena *arena, const ReplList *rl) {
    if (!rl->old_v.count || !f->value_count) return false;
    IrValue **by = ONE_NEW_N(arena, IrValue *, f->value_count);
    bool any = false;
    for (uint32_t k = 0; k < rl->old_v.count; k++) {
        IrValue *ov = rl->old_v.items[k];
        IrValue *nv = rl->new_v.items[k];
        if (ov->id < f->value_count && ov != nv) {
            by[ov->id] = nv;
            any = true;
        }
    }
    if (!any) return false;
    ir_replace_uses(f, by);
    return true;
}

/* ---- Escape & Alias Analysis ---- */

typedef enum AddrRootKind {
    ROOT_UNKNOWN = 0,
    ROOT_STACK,   /* alloc_stack */
    ROOT_PARAM,   /* entry block parameter */
    ROOT_GLOBAL,  /* global_addr / global_init_addr */
    ROOT_OBJ,     /* ref_element_addr base object */
    ROOT_BOX,     /* project_box base box */
} AddrRootKind;

typedef enum PathStepKind {
    STEP_FIELD = 1,
    STEP_TUPLE,
    STEP_INDEX_CONST,
} PathStepKind;

typedef struct PathStep {
    PathStepKind kind;
    const void *ptr; /* Dcl* for field */
    uint64_t idx;    /* tuple index or constant element index */
} PathStep;

typedef struct AddrKey {
    AddrRootKind root_kind;
    const void *root; /* IrInst* (stack), IrValue* (param/obj/box/unknown), IrGlobal* (global) */
    const Ty *ty;     /* type of the accessed memory location */
    bool non_escaping;/* true iff ROOT_STACK is provably non-escaping */
    bool exact_path;  /* false if dynamic index or depth exceeded */
    uint32_t path_len;
    PathStep path[CFG_MAX_PATH];
} AddrKey;

typedef enum AliasRes {
    ALIAS_NO = 0,
    ALIAS_MAY,
    ALIAS_MUST,
} AliasRes;

/* Computes which alloc_stack result values are strictly non-escaping.
 * A stack slot is non-escaping iff every use (transitively through pure
 * element/access projections) is a local memory read/write/copy/destroy/dealloc
 * and never escapes as a pointer, call arg, capture, return, or stored value. */
static bool *compute_non_escaping_stacks(const IrFunc *f, Arena *arena) {
    uint32_t vc = f->value_count;
    bool *non_esc = ONE_NEW_N(arena, bool, vc ? vc : 1);
    if (!vc || !f->blocks.count) return non_esc;

    /* Map every derived address back to its originating alloc_stack value id. */
    int32_t *origin = ONE_NEW_N(arena, int32_t, vc);
    for (uint32_t id = 0; id < vc; id++) origin[id] = -1;

    for (uint32_t b = 0; b < f->blocks.count; b++) {
        for (const IrInst *i = f->blocks.items[b]->first; i; i = i->next) {
            if (i->op == IR_ALLOC_STACK_OP && i->result_count == 1) {
                IrValue *sv = i->results[0];
                if (sv->id < vc && sv->is_addr && sv->own == IR_NONE) {
                    non_esc[sv->id] = true;
                    origin[sv->id] = (int32_t)sv->id;
                }
            }
        }
    }

    /* Propagate origins through projections to fixed point. */
    bool changed = true;
    for (uint32_t it = 0; it < 16 && changed; it++) {
        changed = false;
        for (uint32_t b = 0; b < f->blocks.count; b++) {
            for (const IrInst *i = f->blocks.items[b]->first; i; i = i->next) {
                if (i->result_count != 1 || i->operand_count < 1) continue;
                switch (i->op) {
                case IR_BEGIN_ACCESS_OP:
                case IR_STRUCT_ELEMENT_ADDR_OP:
                case IR_TUPLE_ELEMENT_ADDR_OP:
                case IR_INDEX_ADDR_OP:
                case IR_UNCHECKED_ADDR_CAST_OP:
                case IR_ENUM_DATA_ADDR_OP:
                case IR_TAKE_ENUM_DATA_ADDR_OP:
                case IR_INIT_ENUM_DATA_ADDR_OP:
                    break;
                default:
                    continue;
                }
                IrValue *base = i->operands[0];
                IrValue *res = i->results[0];
                if (base->id < vc && res->id < vc && origin[base->id] >= 0 &&
                    origin[res->id] != origin[base->id]) {
                    origin[res->id] = origin[base->id];
                    changed = true;
                }
            }
        }
    }

    /* Disqualify any alloc_stack whose direct or derived address escapes. */
    for (uint32_t b = 0; b < f->blocks.count; b++) {
        for (const IrInst *i = f->blocks.items[b]->first; i; i = i->next) {
            for (uint32_t n = 0; n < i->operand_count; n++) {
                const IrValue *op = i->operands[n];
                if (op->id >= vc) continue;
                int32_t root_id = origin[op->id];
                if (root_id < 0 || !non_esc[root_id]) continue;
                bool ok = false;
                switch (i->op) {
                case IR_LOAD_OP:
                case IR_LOAD_BORROW_OP:
                case IR_DESTROY_ADDR_OP:
                case IR_DEALLOC_STACK_OP:
                case IR_END_ACCESS_OP:
                case IR_FIX_LIFETIME_OP:
                case IR_DEBUG_VALUE_OP:
                case IR_BEGIN_ACCESS_OP:
                case IR_STRUCT_ELEMENT_ADDR_OP:
                case IR_TUPLE_ELEMENT_ADDR_OP:
                case IR_INJECT_ENUM_ADDR_OP:
                case IR_ENUM_DATA_ADDR_OP:
                case IR_TAKE_ENUM_DATA_ADDR_OP:
                case IR_INIT_ENUM_DATA_ADDR_OP:
                    ok = (n == 0);
                    break;
                case IR_INDEX_ADDR_OP:
                    ok = (n == 0);
                    break;
                case IR_STORE_OP:
                    ok = (n == 1 && i->operand_count == 2 && i->operands[0] != op);
                    break;
                case IR_COPY_ADDR_OP:
                    ok = (i->operand_count == 2 && (n == 0 || n == 1));
                    break;
                default:
                    ok = false;
                    break;
                }
                if (!ok) non_esc[root_id] = false;
            }
        }
    }
    return non_esc;
}

static const IrValue *strip_obj_casts(const IrValue *v) {
    for (uint32_t depth = 0; depth < 16 && v && v->def; depth++) {
        switch (v->def->op) {
        case IR_COPY_VALUE_OP:
        case IR_MOVE_VALUE_OP:
        case IR_BEGIN_BORROW_OP:
        case IR_UNCHECKED_OWNERSHIP_OP:
            if (v->def->operand_count == 1) {
                v = v->def->operands[0];
                continue;
            }
            break;
        default:
            break;
        }
        break;
    }
    return v;
}

static void addr_classify(const IrFunc *f, const bool *non_esc, const IrValue *addr,
                          AddrKey *out) {
    memset(out, 0, sizeof(*out));
    if (!addr) {
        out->root_kind = ROOT_UNKNOWN;
        return;
    }
    out->ty = addr->ty;
    out->exact_path = true;

    PathStep rev[CFG_MAX_PATH];
    uint32_t rev_len = 0;
    const IrValue *cur = addr;

    for (uint32_t depth = 0; depth < 24 && cur; depth++) {
        if (!cur->def) {
            if (f->blocks.count && cur->block == f->blocks.items[0]) {
                out->root_kind = ROOT_PARAM;
                out->root = cur;
            } else {
                out->root_kind = ROOT_UNKNOWN;
                out->root = cur;
            }
            break;
        }
        const IrInst *d = cur->def;
        switch (d->op) {
        case IR_BEGIN_ACCESS_OP:
            if (d->operand_count == 1) {
                cur = d->operands[0];
                continue;
            }
            break;
        case IR_STRUCT_ELEMENT_ADDR_OP:
            if (d->operand_count == 1 && rev_len < CFG_MAX_PATH) {
                rev[rev_len++] = (PathStep){.kind = STEP_FIELD, .ptr = d->at.decl};
                cur = d->operands[0];
                continue;
            }
            out->exact_path = false;
            if (d->operand_count == 1) {
                cur = d->operands[0];
                continue;
            }
            break;
        case IR_TUPLE_ELEMENT_ADDR_OP:
            if (d->operand_count == 1 && rev_len < CFG_MAX_PATH) {
                rev[rev_len++] = (PathStep){.kind = STEP_TUPLE, .idx = d->at.index};
                cur = d->operands[0];
                continue;
            }
            out->exact_path = false;
            if (d->operand_count == 1) {
                cur = d->operands[0];
                continue;
            }
            break;
        case IR_INDEX_ADDR_OP:
            if (d->operand_count == 2) {
                uint64_t idx = 0;
                if (get_int_const(d->operands[1], &idx, NULL) && rev_len < CFG_MAX_PATH) {
                    rev[rev_len++] = (PathStep){.kind = STEP_INDEX_CONST, .idx = idx};
                } else {
                    out->exact_path = false;
                }
                cur = d->operands[0];
                continue;
            }
            break;
        case IR_REF_ELEMENT_ADDR_OP:
            if (d->operand_count == 1 && rev_len < CFG_MAX_PATH) {
                rev[rev_len++] = (PathStep){.kind = STEP_FIELD, .ptr = d->at.decl};
                out->root_kind = ROOT_OBJ;
                out->root = strip_obj_casts(d->operands[0]);
                goto done;
            }
            out->root_kind = ROOT_UNKNOWN;
            out->root = cur;
            out->exact_path = false;
            goto done;
        case IR_PROJECT_BOX_OP:
            if (d->operand_count == 1) {
                out->root_kind = ROOT_BOX;
                out->root = strip_obj_casts(d->operands[0]);
                goto done;
            }
            break;
        case IR_ALLOC_STACK_OP:
            out->root_kind = ROOT_STACK;
            out->root = d;
            out->non_escaping = non_esc && cur->id < f->value_count && non_esc[cur->id];
            goto done;
        case IR_GLOBAL_ADDR_OP:
        case IR_GLOBAL_INIT_ADDR_OP:
            if (d->at.global) {
                out->root_kind = ROOT_GLOBAL;
                out->root = d->at.global;
                goto done;
            }
            break;
        case IR_POINTER_TO_ADDRESS_OP:
            if (d->operand_count == 1 && d->operands[0]->def &&
                d->operands[0]->def->op == IR_ADDRESS_TO_POINTER_OP &&
                d->operands[0]->def->operand_count == 1) {
                cur = d->operands[0]->def->operands[0];
                continue;
            }
            out->root_kind = ROOT_UNKNOWN;
            out->root = cur;
            out->exact_path = false;
            goto done;
        default:
            out->root_kind = ROOT_UNKNOWN;
            out->root = cur;
            out->exact_path = false;
            goto done;
        }
        out->root_kind = ROOT_UNKNOWN;
        out->root = cur;
        out->exact_path = false;
        break;
    }

done:
    if (out->root_kind == ROOT_UNKNOWN) {
        out->root = addr;
        out->path_len = 0;
        out->exact_path = false;
        return;
    }
    for (uint32_t k = 0; k < rev_len; k++) {
        out->path[k] = rev[rev_len - 1u - k];
    }
    out->path_len = rev_len;
}

static bool path_step_eq(const PathStep *a, const PathStep *b) {
    return a->kind == b->kind && a->ptr == b->ptr && a->idx == b->idx;
}

static bool addr_key_exact_eq(const AddrKey *a, const AddrKey *b) {
    if (!a->exact_path || !b->exact_path) return false;
    if (a->root_kind != b->root_kind || a->root != b->root || a->ty != b->ty) return false;
    if (a->path_len != b->path_len) return false;
    for (uint32_t k = 0; k < a->path_len; k++) {
        if (!path_step_eq(&a->path[k], &b->path[k])) return false;
    }
    return true;
}

static AliasRes addr_alias(const AddrKey *a, const AddrKey *b) {
    /* Exact identical unknown address pointer still must-alias itself. */
    if (a->root_kind == ROOT_UNKNOWN || b->root_kind == ROOT_UNKNOWN) {
        if (a->root_kind == ROOT_UNKNOWN && b->root_kind == ROOT_UNKNOWN &&
            a->root && a->root == b->root && a->ty == b->ty) {
            return ALIAS_MUST;
        }
        /* A provably non-escaping alloc_stack cannot alias any unknown address. */
        if ((a->root_kind == ROOT_STACK && a->non_escaping) ||
            (b->root_kind == ROOT_STACK && b->non_escaping)) {
            return ALIAS_NO;
        }
        return ALIAS_MAY;
    }

    /* Non-escaping alloc_stack is disjoint from everything else. */
    if (a->root_kind == ROOT_STACK && a->non_escaping) {
        if (b->root_kind != ROOT_STACK || b->root != a->root) return ALIAS_NO;
    } else if (b->root_kind == ROOT_STACK && b->non_escaping) {
        return ALIAS_NO;
    }

    /* Cross-kind alias rules. */
    if (a->root_kind != b->root_kind) {
        /* Distinct storage domains: global vs heap object vs box. */
        if ((a->root_kind == ROOT_GLOBAL && (b->root_kind == ROOT_OBJ || b->root_kind == ROOT_BOX)) ||
            (b->root_kind == ROOT_GLOBAL && (a->root_kind == ROOT_OBJ || a->root_kind == ROOT_BOX)) ||
            (a->root_kind == ROOT_OBJ && b->root_kind == ROOT_BOX) ||
            (b->root_kind == ROOT_OBJ && a->root_kind == ROOT_BOX)) {
            return ALIAS_NO;
        }
        /* ROOT_PARAM may point to a global, heap field, box, or escaped stack slot. */
        return ALIAS_MAY;
    }

    /* Same root kind. */
    if (a->root_kind == ROOT_GLOBAL) {
        if (a->root != b->root) return ALIAS_NO;
    } else if (a->root_kind == ROOT_PARAM) {
        /* Two different address parameters conservatively MAY alias. */
        if (a->root != b->root) return ALIAS_MAY;
    } else if (a->root_kind == ROOT_OBJ) {
        /* Two different class refs might refer to the same object,
         * unless their first stored property field differs. */
        if (a->root != b->root) {
            if (a->path_len > 0 && b->path_len > 0 &&
                a->path[0].kind == STEP_FIELD && b->path[0].kind == STEP_FIELD &&
                a->path[0].ptr != b->path[0].ptr) {
                return ALIAS_NO;
            }
            return ALIAS_MAY;
        }
    } else if (a->root_kind == ROOT_BOX) {
        if (a->root != b->root) return ALIAS_MAY;
    } else if (a->root_kind == ROOT_STACK) {
        if (a->root != b->root) {
            if (a->non_escaping || b->non_escaping) return ALIAS_NO;
            return ALIAS_MAY;
        }
    }

    /* Same root! Compare projection paths step-by-step. */
    if (a->exact_path && b->exact_path) {
        uint32_t min_len = a->path_len < b->path_len ? a->path_len : b->path_len;
        for (uint32_t k = 0; k < min_len; k++) {
            if (a->path[k].kind == b->path[k].kind && !path_step_eq(&a->path[k], &b->path[k])) {
                return ALIAS_NO;
            }
            if (a->path[k].kind != b->path[k].kind) {
                return ALIAS_MAY;
            }
        }
        if (a->path_len == b->path_len && a->ty == b->ty) return ALIAS_MUST;
        return ALIAS_MAY;
    }

    /* At least one path has a dynamic index/overflow; still disjoint if an earlier
     * known field/tuple step differs. */
    uint32_t min_len = a->path_len < b->path_len ? a->path_len : b->path_len;
    for (uint32_t k = 0; k < min_len; k++) {
        if (a->path[k].kind == b->path[k].kind && !path_step_eq(&a->path[k], &b->path[k])) {
            return ALIAS_NO;
        }
        if (a->path[k].kind != b->path[k].kind) break;
    }
    return ALIAS_MAY;
}

static bool inst_clobbers_all_nonlocal(const IrInst *i) {
    if (ir_may_call(i) || ir_may_suspend(i) || ir_may_yield(i)) return true;
    switch (i->op) {
    case IR_DESTROY_VALUE_OP:
    case IR_DEALLOC_BOX_OP:
    case IR_DEALLOC_REF_OP:
    case IR_DEALLOC_PARTIAL_REF_OP:
    case IR_RETAIN_VALUE_OP:
    case IR_RELEASE_VALUE_OP:
    case IR_AUTORELEASE_OP:
    case IR_PACK_ELEMENT_SET_OP:
        return true;
    case IR_BUILTIN_OP:
        return (ir_effects_builtin(i) &
                (IR_EFF_WRITE_MEM | IR_EFF_BARRIER | IR_EFF_RELEASE |
                 IR_EFF_MAY_CALL | IR_EFF_UNKNOWN)) != 0;
    default:
        return false;
    }
}

static bool key_is_local(const AddrKey *k) {
    return k->root_kind == ROOT_STACK && k->non_escaping;
}

static bool is_trivial_store(const IrInst *i) {
    return i->op == IR_STORE_OP && i->operand_count == 2 &&
           (i->at.flags & IR_F_TRIVIAL) &&
           !i->operands[0]->is_addr && i->operands[0]->own == IR_NONE &&
           i->operands[1]->is_addr;
}

static bool is_trivial_load(const IrInst *i) {
    return i->op == IR_LOAD_OP && i->operand_count == 1 && i->result_count == 1 &&
           (i->at.flags & IR_F_TRIVIAL) &&
           i->operands[0]->is_addr &&
           !i->results[0]->is_addr && i->results[0]->own == IR_NONE;
}

typedef ONE_VEC(AddrKey) AddrKeyVec;
typedef ONE_VEC(IrInst *) InstVec;

static int32_t intern_addr_key(Arena *arena, AddrKeyVec *keys, const AddrKey *k) {
    for (uint32_t idx = 0; idx < keys->count; idx++) {
        if (addr_key_exact_eq(&keys->items[idx], k)) return (int32_t)idx;
    }
    if (keys->count >= CFG_MAX_MEM_KEYS) return -1;
    *ONE_PUSH(arena, keys) = *k;
    return (int32_t)(keys->count - 1u);
}

/* =========================================================================
 * Pass 1: Global RLE (Redundant Load Elimination / Store-to-Load Forwarding)
 * ========================================================================= */

static IrValue *rle_top_sentinel(void) {
    static IrValue sentinel;
    return &sentinel;
}

static inline void cfg_bit_set(uint64_t *bits, uint32_t k) {
    bits[k >> 6] |= (UINT64_C(1) << (k & 63u));
}

bool ir_opt_cfg_rle(IrModule *m, IrFunc *f, Arena *arena) {
    (void)m;
    if (!f || f->is_declaration || f->refused || !f->blocks.count || !f->value_count)
        return false;

    /* Fast-path: if there is no trivial load anywhere, RLE cannot eliminate anything. */
    bool has_tload = false;
    for (uint32_t b = 0; b < f->blocks.count && !has_tload; b++) {
        for (const IrInst *i = f->blocks.items[b]->first; i; i = i->next) {
            if (is_trivial_load(i)) { has_tload = true; break; }
        }
    }
    if (!has_tload) return false;

    ir_preds(f);
    uint32_t rpo_n = 0;
    IrBlock *const *rpo = ir_order(f, arena, &rpo_n);
    if (!rpo_n) return false;

    bool *non_esc = compute_non_escaping_stacks(f, arena);

    /* Collect candidate address keys from trivial loads & stores, caching compact key index by value id. */
    uint32_t vc = f->value_count ? f->value_count : 1;
    int32_t *ak_key = ONE_NEW_N(arena, int32_t, vc); /* -2=unseen, -1=overflow, >=0=key idx */
    int32_t *ak_must = ONE_NEW_N(arena, int32_t, vc);
    for (uint32_t id = 0; id < vc; id++) { ak_key[id] = -2; ak_must[id] = -2; }
    AddrKeyVec keys = {0};
    for (uint32_t b = 0; b < rpo_n; b++) {
        for (const IrInst *i = rpo[b]->first; i; i = i->next) {
            const IrValue *ad = NULL;
            if (is_trivial_load(i)) ad = i->operands[0];
            else if (is_trivial_store(i)) ad = i->operands[1];
            else continue;
            if (ad && ad->id < vc) {
                if (ak_key[ad->id] == -2) {
                    AddrKey ak;
                    addr_classify(f, non_esc, ad, &ak);
                    ak_key[ad->id] = intern_addr_key(arena, &keys, &ak);
                }
            } else {
                AddrKey ak;
                addr_classify(f, non_esc, ad, &ak);
                (void)intern_addr_key(arena, &keys, &ak);
            }
        }
    }
    if (!keys.count) return false;

    IrDom *dom = ir_dom(f, arena);
    /* Cleanly declare local bit helper before use (dse_bit_set is defined below). */
    uint32_t kcount = keys.count;
    uint32_t bcap = f->block_count ? f->block_count : 1;
    uint32_t words = (kcount + 63u) >> 6;
    IrValue *TOP = rle_top_sentinel();

    bool *reachable = ONE_NEW_N(arena, bool, bcap);
    for (uint32_t b = 0; b < rpo_n; b++) reachable[rpo[b]->id] = true;

    /* Detect whether the CFG is a DAG (no back-edges in RPO). */
    uint32_t *rpo_pos = ONE_NEW_N(arena, uint32_t, bcap);
    for (uint32_t b = 0; b < bcap; b++) rpo_pos[b] = UINT32_MAX;
    for (uint32_t b = 0; b < rpo_n; b++) rpo_pos[rpo[b]->id] = b;
    bool has_backedge = false;
    for (uint32_t b = 0; b < rpo_n && !has_backedge; b++) {
        const IrInst *term = rpo[b]->last;
        if (!term) continue;
        for (uint32_t s = 0; s < term->at.succ_count; s++) {
            const IrBlock *sb = term->at.succs[s].block;
            if (sb && sb->id < bcap && rpo_pos[sb->id] != UINT32_MAX &&
                rpo_pos[sb->id] <= b) {
                has_backedge = true;
                break;
            }
        }
    }

    typedef enum RleOpKind {
        RLE_OP_CLOBBER_NONLOCAL = 1,
        RLE_OP_CLOBBER_CAST_BR,
        RLE_OP_TRIV_STORE,
        RLE_OP_INVALIDATE_MASK,
        RLE_OP_COPY_ADDR,
        RLE_OP_TRIV_LOAD,
    } RleOpKind;

    typedef struct RleOp {
        RleOpKind kind;
        const IrInst *inst;
        int32_t must_k;      /* -1 if none */
        int32_t src_must_k;  /* for COPY_ADDR */
        uint64_t *kill_mask; /* words long, NULL if none */
        uint64_t *src_kill;  /* for COPY_ADDR [take] */
    } RleOp;

    typedef struct RleBlockOps {
        RleOp *ops;
        uint32_t count;
    } RleBlockOps;

    uint64_t *nonlocal_kill = ONE_NEW_N(arena, uint64_t, words);
    for (uint32_t k = 0; k < kcount; k++) {
        if (!key_is_local(&keys.items[k])) cfg_bit_set(nonlocal_kill, k);
    }

    /* Cache exact key index and kill mask per value id to avoid repeated addr_alias scans. */
    uint64_t **ak_kill = ONE_NEW_N(arena, uint64_t *, vc);
    int32_t *ak_must_store = ONE_NEW_N(arena, int32_t, vc);
    for (uint32_t id = 0; id < vc; id++) ak_must_store[id] = -2;
    RleBlockOps *bops = ONE_NEW_N(arena, RleBlockOps, rpo_n);
    bool *has_kill = ONE_NEW_N(arena, bool, kcount);
    for (uint32_t b = 0; b < rpo_n; b++) {
        IrBlock *bb = rpo[b];
        ONE_VEC(RleOp) list = {0};
        for (const IrInst *i = bb->first; i; i = i->next) {
            if (inst_clobbers_all_nonlocal(i)) {
                uint64_t *km = nonlocal_kill;
                if (i->op != IR_LOAD_OP || (i->at.flags & IR_F_TAKE)) {
                    uint32_t nown = ir_own_operands(i);
                    for (uint32_t n = 0; n < nown; n++) {
                        if (!i->operands[n] || !i->operands[n]->is_addr) continue;
                        AddrKey ak;
                        addr_classify(f, non_esc, i->operands[n], &ak);
                        if (!key_is_local(&ak)) continue;
                        if (km == nonlocal_kill) {
                            km = ONE_NEW_N(arena, uint64_t, words);
                            memcpy(km, nonlocal_kill, sizeof(uint64_t) * words);
                        }
                        for (uint32_t k = 0; k < kcount; k++) {
                            if (addr_alias(&keys.items[k], &ak) != ALIAS_NO) cfg_bit_set(km, k);
                        }
                    }
                }
                *ONE_PUSH(arena, &list) = (RleOp){
                    .kind = (i->op == IR_CHECKED_CAST_ADDR_BR_OP)
                                ? RLE_OP_CLOBBER_CAST_BR
                                : RLE_OP_CLOBBER_NONLOCAL,
                    .inst = i, .must_k = -1, .kill_mask = km,
                };
                continue;
            }
            if (is_trivial_store(i)) {
                const IrValue *dv = i->operands[1];
                uint64_t *km = NULL;
                int32_t mk = -1;
                if (dv && dv->id < vc && ak_kill[dv->id] && ak_must_store[dv->id] != -2) {
                    km = ak_kill[dv->id];
                    mk = ak_must_store[dv->id];
                } else {
                    AddrKey dst_local;
                    const AddrKey *dst = &dst_local;
                    if (dv && dv->id < vc && ak_key[dv->id] >= 0) dst = &keys.items[ak_key[dv->id]];
                    else addr_classify(f, non_esc, dv, &dst_local);
                    km = ONE_NEW_N(arena, uint64_t, words);
                    bool exact_ok = (dst->exact_path || dst->root_kind == ROOT_UNKNOWN);
                    for (uint32_t k = 0; k < kcount; k++) {
                        AliasRes ar = addr_alias(&keys.items[k], dst);
                        if (ar != ALIAS_NO) cfg_bit_set(km, k);
                        if (ar == ALIAS_MUST && mk < 0 && exact_ok) mk = (int32_t)k;
                    }
                    if (dv && dv->id < vc) {
                        ak_kill[dv->id] = km;
                        ak_must_store[dv->id] = mk;
                    }
                }
                *ONE_PUSH(arena, &list) = (RleOp){
                    .kind = RLE_OP_TRIV_STORE, .inst = i, .must_k = mk, .kill_mask = km,
                };
                continue;
            }
            if ((i->op == IR_STORE_OP || i->op == IR_STORE_BORROW_OP) && i->operand_count == 2) {
                const IrValue *dv = i->operands[1];
                uint64_t *km = NULL;
                bool any_k = false;
                if (dv && dv->id < vc && ak_kill[dv->id]) {
                    km = ak_kill[dv->id];
                    for (uint32_t w = 0; w < words; w++) if (km[w]) { any_k = true; break; }
                } else {
                    AddrKey dst;
                    addr_classify(f, non_esc, dv, &dst);
                    km = ONE_NEW_N(arena, uint64_t, words);
                    int32_t mk = -1;
                    bool exact_ok = (dst.exact_path || dst.root_kind == ROOT_UNKNOWN);
                    for (uint32_t k = 0; k < kcount; k++) {
                        AliasRes ar = addr_alias(&keys.items[k], &dst);
                        if (ar != ALIAS_NO) { cfg_bit_set(km, k); any_k = true; }
                        if (ar == ALIAS_MUST && mk < 0 && exact_ok) mk = (int32_t)k;
                    }
                    if (dv && dv->id < vc) { ak_kill[dv->id] = km; ak_must_store[dv->id] = mk; }
                }
                if (any_k) {
                    *ONE_PUSH(arena, &list) = (RleOp){
                        .kind = RLE_OP_INVALIDATE_MASK, .inst = i, .must_k = -1, .kill_mask = km,
                    };
                }
                continue;
            }
            if (i->op == IR_COPY_ADDR_OP && i->operand_count == 2) {
                AddrKey src, dst;
                addr_classify(f, non_esc, i->operands[0], &src);
                addr_classify(f, non_esc, i->operands[1], &dst);
                int32_t sk = -1, dk = -1;
                uint64_t *dkm = ONE_NEW_N(arena, uint64_t, words);
                uint64_t *skm = (i->at.flags & IR_F_TAKE) ? ONE_NEW_N(arena, uint64_t, words) : NULL;
                for (uint32_t k = 0; k < kcount; k++) {
                    AliasRes as = addr_alias(&keys.items[k], &src);
                    AliasRes ad = addr_alias(&keys.items[k], &dst);
                    if (as == ALIAS_MUST && sk < 0) sk = (int32_t)k;
                    if (ad == ALIAS_MUST && dk < 0) dk = (int32_t)k;
                    if (ad != ALIAS_NO) cfg_bit_set(dkm, k);
                    if (skm && as != ALIAS_NO) cfg_bit_set(skm, k);
                }
                *ONE_PUSH(arena, &list) = (RleOp){
                    .kind = RLE_OP_COPY_ADDR, .inst = i,
                    .must_k = dk, .src_must_k = sk,
                    .kill_mask = dkm, .src_kill = skm,
                };
                continue;
            }
            if (i->op == IR_DESTROY_ADDR_OP || i->op == IR_DEALLOC_STACK_OP ||
                i->op == IR_INJECT_ENUM_ADDR_OP || i->op == IR_TAKE_ENUM_DATA_ADDR_OP ||
                i->op == IR_INIT_ENUM_DATA_ADDR_OP || i->op == IR_INIT_EXISTENTIAL_ADDR_OP ||
                i->op == IR_DEINIT_EXISTENTIAL_ADDR_OP || i->op == IR_STORE_REF_OP) {
                uint32_t op_idx = (i->op == IR_STORE_REF_OP && i->operand_count >= 2) ? 1u : 0u;
                if (op_idx < i->operand_count && i->operands[op_idx]->is_addr) {
                    const IrValue *av = i->operands[op_idx];
                    uint64_t *km = NULL;
                    bool any_k = false;
                    if (av && av->id < vc && ak_kill[av->id]) {
                        km = ak_kill[av->id];
                        for (uint32_t w = 0; w < words; w++) if (km[w]) { any_k = true; break; }
                    } else {
                        AddrKey ak;
                        addr_classify(f, non_esc, av, &ak);
                        km = ONE_NEW_N(arena, uint64_t, words);
                        int32_t mk = -1;
                        bool exact_ok = (ak.exact_path || ak.root_kind == ROOT_UNKNOWN);
                        for (uint32_t k = 0; k < kcount; k++) {
                            AliasRes ar = addr_alias(&keys.items[k], &ak);
                            if (ar != ALIAS_NO) { cfg_bit_set(km, k); any_k = true; }
                            if (ar == ALIAS_MUST && mk < 0 && exact_ok) mk = (int32_t)k;
                        }
                        if (av && av->id < vc) { ak_kill[av->id] = km; ak_must_store[av->id] = mk; }
                    }
                    if (any_k) {
                        *ONE_PUSH(arena, &list) = (RleOp){
                            .kind = RLE_OP_INVALIDATE_MASK, .inst = i, .must_k = -1, .kill_mask = km,
                        };
                    }
                }
                continue;
            }
            if (is_trivial_load(i)) {
                const IrValue *lv = i->operands[0];
                int32_t mk = -1;
                if (lv && lv->id < vc && ak_must[lv->id] != -2) {
                    mk = ak_must[lv->id];
                } else {
                    AddrKey lk_local;
                    const AddrKey *lk = &lk_local;
                    if (lv && lv->id < vc && ak_key[lv->id] >= 0) lk = &keys.items[ak_key[lv->id]];
                    else addr_classify(f, non_esc, lv, &lk_local);
                    for (uint32_t k = 0; k < kcount; k++) {
                        if (addr_alias(&keys.items[k], lk) == ALIAS_MUST) { mk = (int32_t)k; break; }
                    }
                    if (lv && lv->id < vc) ak_must[lv->id] = mk;
                }
                if (mk >= 0) {
                    *ONE_PUSH(arena, &list) = (RleOp){
                        .kind = RLE_OP_TRIV_LOAD, .inst = i, .must_k = mk,
                    };
                }
                continue;
            }
            if (i->op == IR_LOAD_OP && (i->at.flags & IR_F_TAKE) && i->operand_count == 1) {
                AddrKey lk;
                addr_classify(f, non_esc, i->operands[0], &lk);
                uint64_t *km = ONE_NEW_N(arena, uint64_t, words);
                bool any_k = false;
                for (uint32_t k = 0; k < kcount; k++) {
                    if (addr_alias(&keys.items[k], &lk) != ALIAS_NO) {
                        cfg_bit_set(km, k);
                        any_k = true;
                    }
                }
                if (any_k) {
                    *ONE_PUSH(arena, &list) = (RleOp){
                        .kind = RLE_OP_INVALIDATE_MASK, .inst = i, .must_k = -1, .kill_mask = km,
                    };
                }
                continue;
            }
        }
        bops[b].ops = list.items;
        bops[b].count = list.count;
    }
    (void)has_kill;

    IrValue ***in_val = ONE_NEW_N(arena, IrValue **, bcap);
    IrValue ***out_val = ONE_NEW_N(arena, IrValue **, bcap);
    for (uint32_t b = 0; b < rpo_n; b++) {
        uint32_t bid = rpo[b]->id;
        in_val[bid] = ONE_NEW_N(arena, IrValue *, kcount);
        out_val[bid] = ONE_NEW_N(arena, IrValue *, kcount);
        IrValue *init = (rpo[b] == f->blocks.items[0]) ? NULL : TOP;
        for (uint32_t k = 0; k < kcount; k++) {
            in_val[bid][k] = init;
            out_val[bid][k] = TOP;
        }
    }

    IrValue **cur = ONE_NEW_N(arena, IrValue *, kcount);
    uint32_t max_iters = has_backedge ? CFG_MAX_FP_ITERS : 1u;
    bool converged = false;
    for (uint32_t iter = 0; iter < max_iters; iter++) {
        bool fp_changed = false;
        for (uint32_t b = 0; b < rpo_n; b++) {
            IrBlock *bb = rpo[b];
            uint32_t bid = bb->id;
            if (bb != f->blocks.items[0]) {
                uint32_t pc = bb->preds.count;
                if (pc == 1) {
                    IrBlock *pb = bb->preds.items[0];
                    if (pb && pb->id < bcap && reachable[pb->id]) {
                        IrValue *const *po = out_val[pb->id];
                        IrValue **iv = in_val[bid];
                        for (uint32_t k = 0; k < kcount; k++) {
                            IrValue *pv = po[k];
                            if (pv == TOP) pv = NULL;
                            else if (pv && !value_dominates_block_entry(dom, pv, bb)) pv = NULL;
                            if (iv[k] != pv) {
                                iv[k] = pv;
                                fp_changed = true;
                            }
                        }
                    } else {
                        for (uint32_t k = 0; k < kcount; k++) {
                            if (in_val[bid][k] != NULL) {
                                in_val[bid][k] = NULL;
                                fp_changed = true;
                            }
                        }
                    }
                } else {
                    for (uint32_t k = 0; k < kcount; k++) {
                        IrValue *meet = TOP;
                        for (uint32_t p = 0; p < pc; p++) {
                            IrBlock *pb = bb->preds.items[p];
                            if (!pb || pb->id >= bcap || !reachable[pb->id]) continue;
                            IrValue *pv = out_val[pb->id][k];
                            if (pv == TOP) continue;
                            if (pv == NULL) {
                                meet = NULL;
                                break;
                            }
                            if (!value_dominates_block_entry(dom, pv, bb)) {
                                meet = NULL;
                                break;
                            }
                            if (meet == TOP) meet = pv;
                            else if (meet != pv) {
                                meet = NULL;
                                break;
                            }
                        }
                        if (meet == TOP) meet = NULL;
                        if (in_val[bid][k] != meet) {
                            in_val[bid][k] = meet;
                            fp_changed = true;
                        }
                    }
                }
            }

            memcpy(cur, in_val[bid], sizeof(IrValue *) * kcount);
            const RleOp *ops = bops[b].ops;
            uint32_t nops = bops[b].count;
            for (uint32_t oi = 0; oi < nops; oi++) {
                const RleOp *op = &ops[oi];
                switch (op->kind) {
                case RLE_OP_CLOBBER_NONLOCAL:
                case RLE_OP_CLOBBER_CAST_BR:
                case RLE_OP_INVALIDATE_MASK:
                    for (uint32_t w = 0; w < words; w++) {
                        uint64_t m = op->kill_mask[w];
                        while (m) {
                            uint32_t bit = (uint32_t)__builtin_ctzll(m);
                            cur[(w << 6) + bit] = NULL;
                            m &= m - 1u;
                        }
                    }
                    break;
                case RLE_OP_TRIV_STORE:
                    for (uint32_t w = 0; w < words; w++) {
                        uint64_t m = op->kill_mask[w];
                        while (m) {
                            uint32_t bit = (uint32_t)__builtin_ctzll(m);
                            cur[(w << 6) + bit] = NULL;
                            m &= m - 1u;
                        }
                    }
                    if (op->must_k >= 0) cur[op->must_k] = op->inst->operands[0];
                    break;
                case RLE_OP_COPY_ADDR: {
                    IrValue *fwd = NULL;
                    if (op->src_must_k >= 0) {
                        IrValue *sv = cur[op->src_must_k];
                        if (sv && sv != TOP) fwd = sv;
                    }
                    for (uint32_t w = 0; w < words; w++) {
                        uint64_t m = op->kill_mask[w];
                        while (m) {
                            uint32_t bit = (uint32_t)__builtin_ctzll(m);
                            cur[(w << 6) + bit] = NULL;
                            m &= m - 1u;
                        }
                    }
                    if (op->src_kill) {
                        for (uint32_t w = 0; w < words; w++) {
                            uint64_t m = op->src_kill[w];
                            while (m) {
                                uint32_t bit = (uint32_t)__builtin_ctzll(m);
                                cur[(w << 6) + bit] = NULL;
                                m &= m - 1u;
                            }
                        }
                    }
                    if (fwd && op->must_k >= 0 && keys.items[op->must_k].ty == fwd->ty &&
                        fwd->own == IR_NONE && !fwd->is_addr) {
                        cur[op->must_k] = fwd;
                    }
                    break;
                }
                case RLE_OP_TRIV_LOAD: {
                    IrValue *avail = cur[op->must_k];
                    if (!avail || avail == TOP ||
                        avail->ty != op->inst->results[0]->ty ||
                        avail->own != IR_NONE || avail->is_addr) {
                        cur[op->must_k] = op->inst->results[0];
                    }
                    break;
                }
                }
            }
            if (memcmp(out_val[bid], cur, sizeof(IrValue *) * kcount) != 0) {
                memcpy(out_val[bid], cur, sizeof(IrValue *) * kcount);
                fp_changed = true;
            }
        }
        if (!has_backedge || !fp_changed) {
            converged = true;
            break;
        }
    }

    if (!converged) return false;

    /* Emit replacements only after complete convergence. */
    ReplList rl = {0};
    InstVec dead = {0};
    for (uint32_t b = 0; b < rpo_n; b++) {
        IrBlock *bb = rpo[b];
        memcpy(cur, in_val[bb->id], sizeof(IrValue *) * kcount);
        const RleOp *ops = bops[b].ops;
        uint32_t nops = bops[b].count;
        for (uint32_t oi = 0; oi < nops; oi++) {
            const RleOp *op = &ops[oi];
            switch (op->kind) {
            case RLE_OP_CLOBBER_NONLOCAL:
            case RLE_OP_CLOBBER_CAST_BR:
            case RLE_OP_INVALIDATE_MASK:
                for (uint32_t w = 0; w < words; w++) {
                    uint64_t m = op->kill_mask[w];
                    while (m) {
                        uint32_t bit = (uint32_t)__builtin_ctzll(m);
                        cur[(w << 6) + bit] = NULL;
                        m &= m - 1u;
                    }
                }
                break;
            case RLE_OP_TRIV_STORE:
                for (uint32_t w = 0; w < words; w++) {
                    uint64_t m = op->kill_mask[w];
                    while (m) {
                        uint32_t bit = (uint32_t)__builtin_ctzll(m);
                        cur[(w << 6) + bit] = NULL;
                        m &= m - 1u;
                    }
                }
                if (op->must_k >= 0) cur[op->must_k] = op->inst->operands[0];
                break;
            case RLE_OP_COPY_ADDR: {
                IrValue *fwd = NULL;
                if (op->src_must_k >= 0) {
                    IrValue *sv = cur[op->src_must_k];
                    if (sv && sv != TOP) fwd = sv;
                }
                for (uint32_t w = 0; w < words; w++) {
                    uint64_t m = op->kill_mask[w];
                    while (m) {
                        uint32_t bit = (uint32_t)__builtin_ctzll(m);
                        cur[(w << 6) + bit] = NULL;
                        m &= m - 1u;
                    }
                }
                if (op->src_kill) {
                    for (uint32_t w = 0; w < words; w++) {
                        uint64_t m = op->src_kill[w];
                        while (m) {
                            uint32_t bit = (uint32_t)__builtin_ctzll(m);
                            cur[(w << 6) + bit] = NULL;
                            m &= m - 1u;
                        }
                    }
                }
                if (fwd && op->must_k >= 0 && keys.items[op->must_k].ty == fwd->ty &&
                    fwd->own == IR_NONE && !fwd->is_addr) {
                    cur[op->must_k] = fwd;
                }
                break;
            }
            case RLE_OP_TRIV_LOAD: {
                IrValue *avail = cur[op->must_k];
                if (avail && avail != TOP &&
                    avail->ty == op->inst->results[0]->ty &&
                    avail->own == IR_NONE && !avail->is_addr) {
                    if (value_dominates(dom, avail, op->inst)) {
                        repl_add(arena, &rl, op->inst->results[0], avail);
                        *ONE_PUSH(arena, &dead) = (IrInst *)op->inst;
                    }
                } else {
                    cur[op->must_k] = op->inst->results[0];
                }
                break;
            }
            }
        }
    }

    bool changed = false;
    if (rl.old_v.count) changed |= repl_apply(f, arena, &rl);
    for (uint32_t k = 0; k < dead.count; k++) {
        IrInst *di = dead.items[k];
        if (!di->block) continue;
        if (di->result_count && di->results[0]->uses != 0) continue;
        ir_remove(di);
        changed = true;
    }
    return changed;
}

/* =========================================================================
 * Pass 2: Backward-Liveness / Post-Dominator DSE (non-escaping alloc_stack)
 * ========================================================================= */

static bool dse_bit_get(const uint64_t *bits, uint32_t k) {
    return (bits[k >> 6] & (UINT64_C(1) << (k & 63u))) != 0;
}

static void dse_bit_set(uint64_t *bits, uint32_t k) {
    bits[k >> 6] |= (UINT64_C(1) << (k & 63u));
}

static void dse_bit_clr(uint64_t *bits, uint32_t k) {
    bits[k >> 6] &= ~(UINT64_C(1) << (k & 63u));
}

static bool is_trivial_type_cfg(const IrModule *m, const IrFunc *f, const Ty *ty) {
    if (!m || !m->cx || !f || !ty) return false;
    TlClass cls = tl_class(m->cx, ty, f->generics);
    return cls.known && cls.trivial && !cls.address_only;
}

static bool cleanup_dead_alloc_stacks(IrModule *m, IrFunc *f, const bool *non_esc,
                                      const bool *pinned, uint32_t vc, Arena *arena) {
    /* Compact O(N) pass: only allocate use vectors for candidate alloc_stacks. */
    uint8_t *state = ONE_NEW_N(arena, uint8_t, vc ? vc : 1); /* 0=skip, 1=ok_no_dealloc, 2=ok_has_dealloc, 3=bad */
    bool *allow_destroy = ONE_NEW_N(arena, bool, vc ? vc : 1);
    uint32_t *cand_slot = ONE_NEW_N(arena, uint32_t, vc ? vc : 1);
    uint32_t cand_count = 0;
    for (uint32_t b = 0; b < f->blocks.count; b++) {
        for (const IrInst *i = f->blocks.items[b]->first; i; i = i->next) {
            if (i->op != IR_ALLOC_STACK_OP || i->result_count != 1) continue;
            IrValue *sv = i->results[0];
            if (sv->id >= vc || !non_esc[sv->id] || pinned[sv->id]) continue;
            state[sv->id] = 1;
            allow_destroy[sv->id] = is_trivial_type_cfg(m, f, sv->ty);
            cand_slot[sv->id] = cand_count++;
        }
    }
    if (!cand_count) return false;
    InstVec *uses = ONE_NEW_N(arena, InstVec, cand_count);
    for (uint32_t b = 0; b < f->blocks.count; b++) {
        for (IrInst *u = f->blocks.items[b]->first; u; u = u->next) {
            for (uint32_t n = 0; n < u->operand_count; n++) {
                const IrValue *op = u->operands[n];
                if (!op || op->id >= vc) continue;
                uint8_t st = state[op->id];
                if (st != 1 && st != 2) continue;
                if (u->op == IR_DEALLOC_STACK_OP && u->operand_count == 1 && n == 0) {
                    state[op->id] = 2;
                    *ONE_PUSH(arena, &uses[cand_slot[op->id]]) = u;
                } else if (allow_destroy[op->id] && u->op == IR_DESTROY_ADDR_OP &&
                           u->operand_count == 1 && n == 0) {
                    *ONE_PUSH(arena, &uses[cand_slot[op->id]]) = u;
                } else {
                    state[op->id] = 3;
                }
            }
        }
    }
    bool changed = false;
    for (uint32_t b = 0; b < f->blocks.count; b++) {
        for (IrInst *i = f->blocks.items[b]->first; i;) {
            IrInst *next = i->next;
            if (i->op == IR_ALLOC_STACK_OP && i->result_count == 1) {
                IrValue *sv = i->results[0];
                if (sv->id < vc && state[sv->id] == 2) {
                    InstVec *uv = &uses[cand_slot[sv->id]];
                    for (uint32_t d = 0; d < uv->count; d++) {
                        if (uv->items[d]->block) ir_remove(uv->items[d]);
                    }
                    if (sv->uses == 0 && i->block) {
                        ir_remove(i);
                        changed = true;
                    }
                }
            }
            i = next;
        }
    }
    return changed;
}

static bool cleanup_dead_partial_apply_on_stack(const IrModule *m, IrFunc *f,
                                                const bool *pinned, uint32_t vc,
                                                Arena *arena) {
    /* Compact O(N) pass: only allocate use vectors for candidate partial_applies. */
    uint8_t *state = ONE_NEW_N(arena, uint8_t, vc ? vc : 1);
    uint32_t *cand_slot = ONE_NEW_N(arena, uint32_t, vc ? vc : 1);
    uint32_t cand_count = 0;
    for (uint32_t b = 0; b < f->blocks.count; b++) {
        for (const IrInst *i = f->blocks.items[b]->first; i; i = i->next) {
            if (i->op != IR_PARTIAL_APPLY_OP || !(i->at.flags & IR_F_ON_STACK) ||
                i->result_count != 1 || i->operand_count < 1) continue;
            IrValue *cv = i->results[0];
            if (cv->id >= vc || pinned[cv->id]) continue;
            bool caps_ok = true;
            for (uint32_t n = 1; n < i->operand_count; n++) {
                const IrValue *cap = i->operands[n];
                if (!cap || cap->is_addr || cap->own != IR_NONE ||
                    !is_trivial_type_cfg(m, f, cap->ty)) {
                    caps_ok = false;
                    break;
                }
            }
            if (!caps_ok) continue;
            state[cv->id] = 1;
            cand_slot[cv->id] = cand_count++;
        }
    }
    if (!cand_count) return false;
    InstVec *uses = ONE_NEW_N(arena, InstVec, cand_count);
    for (uint32_t b = 0; b < f->blocks.count; b++) {
        for (IrInst *u = f->blocks.items[b]->first; u; u = u->next) {
            for (uint32_t n = 0; n < u->operand_count; n++) {
                const IrValue *op = u->operands[n];
                if (!op || op->id >= vc) continue;
                uint8_t st = state[op->id];
                if (st != 1 && st != 2) continue;
                if (u->op == IR_DEALLOC_STACK_OP && u->operand_count == 1 && n == 0) {
                    state[op->id] = 2;
                    *ONE_PUSH(arena, &uses[cand_slot[op->id]]) = u;
                } else if ((u->op == IR_DEBUG_VALUE_OP || u->op == IR_FIX_LIFETIME_OP) &&
                           n == 0) {
                    *ONE_PUSH(arena, &uses[cand_slot[op->id]]) = u;
                } else {
                    state[op->id] = 3;
                }
            }
        }
    }
    bool changed = false;
    for (uint32_t b = 0; b < f->blocks.count; b++) {
        for (IrInst *i = f->blocks.items[b]->first; i;) {
            IrInst *next = i->next;
            if (i->op == IR_PARTIAL_APPLY_OP && (i->at.flags & IR_F_ON_STACK) &&
                i->result_count == 1 && i->operand_count >= 1) {
                IrValue *cv = i->results[0];
                if (cv->id < vc && state[cv->id] == 2) {
                    InstVec *uv = &uses[cand_slot[cv->id]];
                    for (uint32_t d = 0; d < uv->count; d++) {
                        if (uv->items[d]->block) ir_remove(uv->items[d]);
                    }
                    if (cv->uses == 0 && i->block) {
                        ir_remove(i);
                        changed = true;
                    }
                }
            }
            i = next;
        }
    }
    return changed;
}

/* Matches the strict direct-use local stack check used by proof validators:
 * an alloc_stack slot whose writes are strictly local and never projected,
 * copied by address, escaped, or passed to a call. */
static bool *compute_strict_local_stacks(const IrFunc *f, Arena *arena) {
    uint32_t vc = f->value_count;
    bool *loc = ONE_NEW_N(arena, bool, vc ? vc : 1);
    if (!vc || !f->blocks.count) return loc;
    for (uint32_t b = 0; b < f->blocks.count; b++) {
        for (const IrInst *i = f->blocks.items[b]->first; i; i = i->next) {
            if (i->op == IR_ALLOC_STACK_OP && i->result_count == 1) {
                IrValue *sv = i->results[0];
                if (sv->is_addr && sv->own == IR_NONE && sv->id < vc) loc[sv->id] = true;
            }
        }
    }
    for (uint32_t b = 0; b < f->blocks.count; b++) {
        for (const IrInst *i = f->blocks.items[b]->first; i; i = i->next) {
            for (uint32_t n = 0; n < i->operand_count; n++) {
                const IrValue *op = i->operands[n];
                if (!op || op->id >= vc || !loc[op->id]) continue;
                bool ok = false;
                if (i->op == IR_STORE_OP && n == 1 && i->operand_count == 2) ok = true;
                else if (i->op == IR_LOAD_OP && n == 0 && i->operand_count == 1) ok = true;
                else if (i->op == IR_DEALLOC_STACK_OP && n == 0 && i->operand_count == 1) ok = true;
                else if (i->op == IR_DESTROY_ADDR_OP && n == 0 && i->operand_count == 1) ok = true;
                if (!ok) loc[op->id] = false;
            }
        }
    }
    return loc;
}

bool ir_opt_cfg_dse(IrModule *m, IrFunc *f, Arena *arena) {
    if (!f || f->is_declaration || f->refused || !f->blocks.count || !f->value_count)
        return false;

    bool has_alloc = false, has_tstore = false;
    for (uint32_t b = 0; b < f->blocks.count && !(has_alloc && has_tstore); b++) {
        for (const IrInst *i = f->blocks.items[b]->first; i; i = i->next) {
            if (i->op == IR_ALLOC_STACK_OP) has_alloc = true;
            else if (is_trivial_store(i)) has_tstore = true;
        }
    }
    if (!has_alloc || !has_tstore) return false;

    uint32_t vc = f->value_count;
    bool *pinned = build_pinned_values(f, arena);
    bool *non_esc = compute_strict_local_stacks(f, arena);

    /* Keep storage referenced by a scope alive. Its contents are only
     * observable through explicit reads when variable debugging is off. */
    bool keep_writes = !m || !m->cx || !m->cx->options || m->cx->options->optimize != ONE_LEVEL_SPEED ||
                       m->cx->options->debug_variables;
    AddrKeyVec keys = {0};
    for (uint32_t b = 0; b < f->blocks.count; b++) {
        for (const IrInst *i = f->blocks.items[b]->first; i; i = i->next) {
            if (!is_trivial_store(i)) continue;
            AddrKey ak;
            addr_classify(f, non_esc, i->operands[1], &ak);
            if (!key_is_local(&ak)) continue;
            const IrInst *root_inst = (const IrInst *)ak.root;
            if (root_inst->result_count != 1 || (keep_writes && pinned[root_inst->results[0]->id])) continue;
            (void)intern_addr_key(arena, &keys, &ak);
        }
    }
    if (!keys.count) return false;

    ir_preds(f);
    uint32_t rpo_n = 0;
    IrBlock *const *rpo = ir_order(f, arena, &rpo_n);
    if (!rpo_n) return false;

    uint32_t kcount = keys.count;
    uint32_t words = (kcount + 63u) >> 6;
    uint32_t bcap = f->block_count ? f->block_count : 1;

    uint64_t **live_in = ONE_NEW_N(arena, uint64_t *, bcap);
    uint64_t **live_out = ONE_NEW_N(arena, uint64_t *, bcap);
    for (uint32_t b = 0; b < rpo_n; b++) {
        uint32_t bid = rpo[b]->id;
        live_in[bid] = ONE_NEW_N(arena, uint64_t, words);
        live_out[bid] = ONE_NEW_N(arena, uint64_t, words);
    }
    uint64_t *cur = ONE_NEW_N(arena, uint64_t, words);

    /* Precompose per-block backward transfer: live_in = (live_out & ~kill) | gen. */
    uint64_t **blk_kill = ONE_NEW_N(arena, uint64_t *, rpo_n);
    uint64_t **blk_gen = ONE_NEW_N(arena, uint64_t *, rpo_n);
    for (uint32_t b = 0; b < rpo_n; b++) {
        IrBlock *bb = rpo[b];
        uint64_t *bk = ONE_NEW_N(arena, uint64_t, words);
        uint64_t *bg = ONE_NEW_N(arena, uint64_t, words);
        for (const IrInst *i = bb->last; i; i = i->prev) {
            if (i->op == IR_STORE_OP && i->operand_count == 2) {
                AddrKey dst;
                addr_classify(f, non_esc, i->operands[1], &dst);
                if (key_is_local(&dst) && is_trivial_store(i)) {
                    for (uint32_t k = 0; k < kcount; k++) {
                        if (addr_alias(&keys.items[k], &dst) == ALIAS_MUST) {
                            dse_bit_clr(bg, k);
                            dse_bit_set(bk, k);
                        }
                    }
                }
            } else if (i->op == IR_LOAD_OP || i->op == IR_LOAD_BORROW_OP) {
                if (i->operand_count >= 1 && i->operands[0]->is_addr) {
                    AddrKey lk;
                    addr_classify(f, non_esc, i->operands[0], &lk);
                    for (uint32_t k = 0; k < kcount; k++) {
                        if (addr_alias(&keys.items[k], &lk) != ALIAS_NO) {
                            dse_bit_set(bg, k);
                            dse_bit_clr(bk, k);
                        }
                    }
                }
            } else if (i->op == IR_COPY_ADDR_OP && i->operand_count == 2) {
                AddrKey src, dst;
                addr_classify(f, non_esc, i->operands[0], &src);
                addr_classify(f, non_esc, i->operands[1], &dst);
                if (key_is_local(&dst) && addr_alias(&src, &dst) == ALIAS_NO) {
                    for (uint32_t k = 0; k < kcount; k++) {
                        if (addr_alias(&keys.items[k], &dst) == ALIAS_MUST) {
                            dse_bit_clr(bg, k);
                            dse_bit_set(bk, k);
                        }
                    }
                }
                for (uint32_t k = 0; k < kcount; k++) {
                    if (addr_alias(&keys.items[k], &src) != ALIAS_NO) {
                        dse_bit_set(bg, k);
                        dse_bit_clr(bk, k);
                    }
                }
            } else if (i->op == IR_DESTROY_ADDR_OP || i->op == IR_DEALLOC_STACK_OP) {
                if (i->operand_count >= 1 && i->operands[0]->is_addr) {
                    AddrKey ak;
                    addr_classify(f, non_esc, i->operands[0], &ak);
                    if (key_is_local(&ak)) {
                        for (uint32_t k = 0; k < kcount; k++) {
                            if (addr_alias(&keys.items[k], &ak) != ALIAS_NO) {
                                dse_bit_clr(bg, k);
                                dse_bit_set(bk, k);
                            }
                        }
                    }
                }
            } else if (i->op == IR_INJECT_ENUM_ADDR_OP || i->op == IR_TAKE_ENUM_DATA_ADDR_OP ||
                       i->op == IR_INIT_ENUM_DATA_ADDR_OP) {
                if (i->operand_count >= 1 && i->operands[0]->is_addr) {
                    AddrKey ak;
                    addr_classify(f, non_esc, i->operands[0], &ak);
                    for (uint32_t k = 0; k < kcount; k++) {
                        if (addr_alias(&keys.items[k], &ak) != ALIAS_NO) {
                            dse_bit_set(bg, k);
                            dse_bit_clr(bk, k);
                        }
                    }
                }
            }
        }
        blk_kill[b] = bk;
        blk_gen[b] = bg;
    }

    bool converged = false;
    for (uint32_t iter = 0; iter < CFG_MAX_FP_ITERS; iter++) {
        bool fp_changed = false;
        for (int32_t b = (int32_t)rpo_n - 1; b >= 0; b--) {
            IrBlock *bb = rpo[b];
            uint32_t bid = bb->id;
            memset(cur, 0, sizeof(uint64_t) * words);
            if (bb->last) {
                for (uint32_t s = 0; s < bb->last->at.succ_count; s++) {
                    IrBlock *sb = bb->last->at.succs[s].block;
                    if (!sb || sb->id >= bcap || !live_in[sb->id]) continue;
                    for (uint32_t w = 0; w < words; w++) cur[w] |= live_in[sb->id][w];
                }
            }
            for (uint32_t w = 0; w < words; w++) {
                if (live_out[bid][w] != cur[w]) {
                    live_out[bid][w] = cur[w];
                    fp_changed = true;
                }
            }
            const uint64_t *bk = blk_kill[b];
            const uint64_t *bg = blk_gen[b];
            for (uint32_t w = 0; w < words; w++) {
                uint64_t nv = (cur[w] & ~bk[w]) | bg[w];
                if (live_in[bid][w] != nv) {
                    live_in[bid][w] = nv;
                    fp_changed = true;
                }
            }
        }
        if (!fp_changed) {
            converged = true;
            break;
        }
    }

    if (!converged) return false;

    /* Collect dead trivial stores to non-escaping alloc_stack slots. */
    ONE_VEC(IrInst *) dead = {0};
    for (uint32_t b = 0; b < rpo_n; b++) {
        IrBlock *bb = rpo[b];
        memcpy(cur, live_out[bb->id], sizeof(uint64_t) * words);
        for (IrInst *i = bb->last; i; i = i->prev) {
            if (is_trivial_store(i)) {
                AddrKey dst;
                addr_classify(f, non_esc, i->operands[1], &dst);
                if (key_is_local(&dst)) {
                    const IrInst *root_inst = (const IrInst *)dst.root;
                    if (root_inst->result_count == 1 && (!keep_writes || !pinned[root_inst->results[0]->id])) {
                        int32_t matched = -1;
                        for (uint32_t k = 0; k < kcount; k++) {
                            if (addr_alias(&keys.items[k], &dst) == ALIAS_MUST) {
                                matched = (int32_t)k;
                                break;
                            }
                        }
                        if (matched >= 0) {
                            /* Check no other overlapping key is live. */
                            bool any_live = false;
                            for (uint32_t k = 0; k < kcount; k++) {
                                if (addr_alias(&keys.items[k], &dst) != ALIAS_NO &&
                                    dse_bit_get(cur, k)) {
                                    any_live = true;
                                    break;
                                }
                            }
                            if (!any_live) {
                                *ONE_PUSH(arena, &dead) = i;
                                continue;
                            }
                            dse_bit_clr(cur, (uint32_t)matched);
                            continue;
                        }
                    }
                }
            }
            if (i->op == IR_LOAD_OP || i->op == IR_LOAD_BORROW_OP) {
                if (i->operand_count >= 1 && i->operands[0]->is_addr) {
                    AddrKey lk;
                    addr_classify(f, non_esc, i->operands[0], &lk);
                    for (uint32_t k = 0; k < kcount; k++) {
                        if (addr_alias(&keys.items[k], &lk) != ALIAS_NO) dse_bit_set(cur, k);
                    }
                }
            } else if (i->op == IR_COPY_ADDR_OP && i->operand_count == 2) {
                AddrKey src, dst;
                addr_classify(f, non_esc, i->operands[0], &src);
                addr_classify(f, non_esc, i->operands[1], &dst);
                if (key_is_local(&dst) && addr_alias(&src, &dst) == ALIAS_NO) {
                    for (uint32_t k = 0; k < kcount; k++) {
                        if (addr_alias(&keys.items[k], &dst) == ALIAS_MUST) dse_bit_clr(cur, k);
                    }
                }
                for (uint32_t k = 0; k < kcount; k++) {
                    if (addr_alias(&keys.items[k], &src) != ALIAS_NO) dse_bit_set(cur, k);
                }
            } else if (i->op == IR_DESTROY_ADDR_OP || i->op == IR_DEALLOC_STACK_OP) {
                if (i->operand_count >= 1 && i->operands[0]->is_addr) {
                    AddrKey ak;
                    addr_classify(f, non_esc, i->operands[0], &ak);
                    if (key_is_local(&ak)) {
                        for (uint32_t k = 0; k < kcount; k++) {
                            if (addr_alias(&keys.items[k], &ak) != ALIAS_NO) dse_bit_clr(cur, k);
                        }
                    }
                }
            } else if (i->op == IR_INJECT_ENUM_ADDR_OP || i->op == IR_TAKE_ENUM_DATA_ADDR_OP ||
                       i->op == IR_INIT_ENUM_DATA_ADDR_OP) {
                if (i->operand_count >= 1 && i->operands[0]->is_addr) {
                    AddrKey ak;
                    addr_classify(f, non_esc, i->operands[0], &ak);
                    for (uint32_t k = 0; k < kcount; k++) {
                        if (addr_alias(&keys.items[k], &ak) != ALIAS_NO) dse_bit_set(cur, k);
                    }
                }
            }
        }
    }

    bool changed = false;
    for (uint32_t k = 0; k < dead.count; k++) {
        IrInst *di = dead.items[k];
        if (di->block) {
            ir_remove(di);
            changed = true;
        }
    }
    if (changed) {
        (void)cleanup_dead_alloc_stacks(m, f, non_esc, pinned, vc, arena);
    }
    return changed;
}

/* =========================================================================
 * Pass 3: TempRValueElimination (copy_addr src -> dst cleanup)
 * ========================================================================= */

static bool is_benign_between(const IrInst *i) {
    switch (i->op) {
    case IR_DEBUG_VALUE_OP:
    case IR_INTEGER_LITERAL_OP:
    case IR_FLOAT_LITERAL_OP:
    case IR_STRING_LITERAL_OP:
    case IR_FUNCTION_REF_OP:
    case IR_METATYPE_OP:
        return true;
    default:
        return false;
    }
}

static bool slot_only_simple_uses(const IrFunc *f, const IrValue *slot,
                                  uint32_t *store_count_out, IrInst **single_store_out,
                                  uint32_t *copy_src_count_out, IrInst **single_copy_out) {
    uint32_t stores = 0, copy_src = 0;
    IrInst *s_inst = NULL, *c_inst = NULL;
    for (uint32_t b = 0; b < f->blocks.count; b++) {
        for (IrInst *i = f->blocks.items[b]->first; i; i = i->next) {
            for (uint32_t n = 0; n < i->operand_count; n++) {
                if (i->operands[n] != slot) continue;
                if (i->op == IR_STORE_OP && n == 1 && i->operand_count == 2) {
                    stores++;
                    s_inst = i;
                } else if (i->op == IR_COPY_ADDR_OP && n == 0 && i->operand_count == 2 &&
                           i->operands[1] != slot) {
                    copy_src++;
                    c_inst = i;
                } else if (i->op == IR_DEALLOC_STACK_OP && n == 0 && i->operand_count == 1) {
                    /* allowed */
                } else {
                    return false;
                }
            }
        }
    }
    *store_count_out = stores;
    *single_store_out = s_inst;
    *copy_src_count_out = copy_src;
    *single_copy_out = c_inst;
    return true;
}

/* A guaranteed indirect argument stays initialized for the entire call.
 * Project a single observed reference before loading it, avoiding a copy
 * and destruction of both fields. Require a closed, single-block use
 * chain so neither a consuming call nor an escaping alias is rewritten. */
static IrInst *borrow_tuple_argument(IrModule *m, IrFunc *f, IrInst *load) {
    IrInst *split = load->next;
    if (!split || split->op != IR_DESTRUCTURE_TUPLE_OP || split->result_count != 2 ||
        load->at.flags != IR_F_COPY || load->results[0]->uses != 1 ||
        split->operands[0] != load->results[0] || !f->sig) return NULL;
    IrValue *addr = load->operands[0];
    if (addr->def || addr->block != f->blocks.items[0] || !ty_is(addr->ty, TY_TUPLE)) return NULL;
    uint32_t first = ir_sig_first_param(f->sig);
    if (addr->index < first || addr->index - first >= f->sig->param_count ||
        f->sig->params[addr->index - first].conv != IR_INDIRECT_IN_GUARANTEED) return NULL;
    for (unsigned k = 0; k < 2; ++k) {
        IrValue *field = split->results[k];
        if (field->own != IR_OWNED || !ty_is(field->ty, TY_NOMINAL) ||
            !ty_decl(field->ty) || ty_decl(field->ty)->kind != DCL_CLASS) return NULL;
    }
    IrInst *drop = split->next;
    if (!drop || drop->op != IR_DESTROY_VALUE_OP || drop->operands[0]->uses != 1) return NULL;
    unsigned index = drop->operands[0] == split->results[0] ? 1u : 0u;
    if (drop->operands[0] != split->results[1 - index]) return NULL;
    IrValue *field = split->results[index], *receiver = field;
    IrInst *begin = NULL, *method = NULL, *call = NULL, *end = NULL, *release = NULL;
    unsigned arg = 0, budget = 48;
    for (IrInst *i = drop->next; i && budget-- && !release; i = i->next) {
        for (uint32_t k = 0; k < i->operand_count; ++k) {
            if (i->operands[k] == field && i->op == IR_DESTROY_VALUE_OP) {
                release = i;
                break;
            }
            if (i->operands[k] != receiver) continue;
            if (i->op == IR_BEGIN_BORROW_OP && !begin && !method && !call) {
                begin = i;
                receiver = i->results[0];
            } else if (i->op == IR_CLASS_METHOD_OP && !k && !method && !call) {
                method = i;
            } else if (i->op == IR_APPLY_OP && !call && k && ir_own_operands(i) == i->operand_count) {
                const IrSig *sig = ir_call_sig(m->cx, i, f->generics);
                if (!sig || sig->async || sig->coro != IR_CORO_NONE) return NULL;
                unsigned param = k - 1 - ir_sig_first_param(sig);
                if (param >= sig->param_count || sig->params[param].conv != IR_IN_GUARANTEED)
                    return NULL;
                call = i;
                arg = k;
            } else if (i->op == IR_END_BORROW_OP && begin && call && !end) {
                end = i;
            } else return NULL;
        }
    }
    if (!call || !release || (begin && (!end || field->uses != 2)) ||
        receiver->uses != 2u + (method != NULL)) return NULL;
    IrInst *project = ir_insert_before(load, IR_TUPLE_ELEMENT_ADDR_OP, &addr, 1,
                                       &(IrAttrs){.index = index}, NULL, 0);
    IrInst *borrow = ir_insert_before(load, IR_LOAD_BORROW_OP, project->results, 1, NULL, NULL, 0);
    IrValue *loan = borrow->results[0];
    call->operands[arg] = loan;
    if (method) method->operands[0] = loan;
    loan->uses += 1u + (method != NULL);
    receiver->uses -= 1u + (method != NULL);
    ir_insert_before(end ? end : release, IR_END_BORROW_OP, &loan, 1, NULL, NULL, 0);
    if (end) ir_remove(end);
    if (begin) ir_remove(begin);
    ir_remove(release);
    ir_remove(drop);
    ir_remove(split);
    ir_remove(load);
    return borrow;
}

/* Initialize the caller's uninitialized result directly. The original
 * copy stays inside its read access. Only a matching end_access may
 * separate that copy from the consuming move of its private temporary. */
static bool forward_result_copy(IrFunc *f, IrInst *move) {
    IrValue *tmp = move->operands[0], *dst = move->operands[1];
    if (tmp->uses != 3 || dst->uses != 1 || tmp->ty != dst->ty ||
        move->at.flags != (IR_F_INIT | IR_F_TAKE) || !move->next ||
        move->next->op != IR_DEALLOC_STACK_OP || move->next->operands[0] != tmp ||
        dst->def || dst->block != f->blocks.items[0] || !f->sig) return false;
    unsigned index = 0;
    bool result = false;
    for (uint32_t k = 0; k < f->sig->result_count; ++k) {
        IrConv conv = f->sig->results[k].conv;
        if (conv != IR_INDIRECT_OUT && conv != IR_PACK_OUT) continue;
        if (index++ == dst->index) {
            result = conv == IR_INDIRECT_OUT;
            break;
        }
    }
    if (!result) return false;
    IrInst *copy = move->prev;
    if (copy && copy->op == IR_END_ACCESS_OP) {
        IrValue *access = copy->operands[0];
        if (!access->def || access->def->op != IR_BEGIN_ACCESS_OP ||
            access->def->at.number != IR_ACCESS_READ || !copy->prev ||
            copy->prev->op != IR_COPY_ADDR_OP || copy->prev->operands[0] != access) return false;
        copy = copy->prev;
    }
    if (!copy || copy->op != IR_COPY_ADDR_OP || copy->at.flags != IR_F_INIT ||
        copy->operands[1] != tmp || copy->operands[0]->ty != dst->ty) return false;
    copy->operands[1] = dst;
    dst->uses++;
    tmp->uses--;
    ir_remove(move);
    return true;
}

/* A split value may reach a branch through private tag and payload
 * slots. Pass each component alongside the existing join arguments when
 * both incoming edges initialize every slot and the join pops them. */
static bool forward_join_slots(IrModule *m, IrFunc *f, const bool *pinned, uint32_t vc, Arena *arena) {
    if (!m->cx->options || m->cx->options->optimize != ONE_LEVEL_SPEED ||
        m->cx->options->debug_variables || f->blocks.count < 4) return false;
    IrB b = {.m = m, .f = f};
    ReplList repl = {0};
    InstVec dead = {0};
    bool preds = false;
    for (uint32_t k = 1; k < f->blocks.count; ++k) {
        IrBlock *join = f->blocks.items[k];
        IrInst *read = join->first, *term = join->last;
        if (!read || !is_trivial_load(read) || term->op != IR_COND_BR_OP ||
            term->operands[0] != read->results[0] || join->params.count > 6) continue;
        IrInst *payload = read->next;
        if (!payload || !is_trivial_load(payload)) continue;
        IrInst *loads[] = {read, payload};
        IrValue *slots[] = {read->operands[0], payload->operands[0]};
        IrInst *pop = payload->next;
        if (slots[0] == slots[1] || !pop || pop->op != IR_DEALLOC_STACK_OP ||
            pop->operands[0] != slots[1] || !pop->next || pop->next->op != IR_DEALLOC_STACK_OP ||
            pop->next->operands[0] != slots[0] || pop->next->next != term) continue;
        if (!preds) { ir_preds(f); preds = true; }
        if (join->preds.count != 2 || join->preds.items[0] == join->preds.items[1]) continue;
        IrInst *stores[2][2] = {0};
        bool ok = true;
        for (unsigned j = 0; j < 2; ++j) {
            IrValue *a = slots[j];
            if (!a->def || a->def->op != IR_ALLOC_STACK_OP || a->uses != 4 ||
                a->id >= vc || pinned[a->id] || loads[j]->results[0]->id >= vc ||
                pinned[loads[j]->results[0]->id]) { ok = false; break; }
            const TlInfo *t = tl_info(m->cx, a->ty, f->generics);
            if (!t || !t->fixed || !t->is.known || !t->is.trivial || t->is.address_only ||
                t->addressable || t->raw_layout || !t->size || t->size > 16) { ok = false; break; }
        }
        for (unsigned p = 0; p < 2 && ok; ++p) {
            IrBlock *pred = join->preds.items[p];
            IrInst *br = pred->last;
            if (pred == join || !br || br->op != IR_BR_OP || br->operand_count != join->params.count) {
                ok = false;
                break;
            }
            IrInst *st = br->prev;
            for (unsigned j = 0; j < 2; ++j, st = st->prev) {
                if (!st || !is_trivial_store(st)) { ok = false; break; }
                unsigned n = st->operands[1] != slots[0];
                if (st->operands[1] != slots[n] || stores[p][n] || st->operands[0]->ty != slots[n]->ty) {
                    ok = false;
                    break;
                }
                stores[p][n] = st;
            }
        }
        if (!ok) continue;
        uint32_t n = join->params.count;
        for (unsigned p = 0; p < 2; ++p) {
            IrInst *br = join->preds.items[p]->last;
            IrValue *args[8];
            for (uint32_t j = 0; j < n; ++j) args[j] = br->operands[j];
            for (unsigned j = 0; j < 2; ++j) {
                args[n+j] = stores[p][j]->operands[0];
                ir_remove(stores[p][j]);
            }
            replace_term_with_br(f, br, join, args, n + 2);
        }
        ir_remove(pop->next);
        ir_remove(pop);
        for (unsigned j = 0; j < 2; ++j) {
            IrInst *load = loads[j];
            IrValue *param = irb_param(&b, join, slots[j]->ty, false, IR_NONE);
            repl_add(arena, &repl, load->results[0], param);
            *ONE_PUSH(arena, &dead) = load;
            *ONE_PUSH(arena, &dead) = slots[j]->def;
        }
    }
    if (!repl_apply(f, arena, &repl)) return false;
    for (uint32_t j = 0; j < dead.count; ++j) ir_remove(dead.items[j]);
    return true;
}

static const Dcl **private_enum_tags(IrFunc *f, Arena *arena);

/* Folding a switch can leave the copied tag with no observers. Only
 * discard lifetimes of directly represented, copyable, empty cases. */
static bool drop_empty_case_copies(IrFunc *f, const bool *pinned, uint32_t vc, Arena *arena) {
    const Dcl **tags = NULL;
    bool changed = false;
    for (uint32_t b = 0; b < f->blocks.count; ++b) {
        for (IrInst *i = f->blocks.items[b]->first, *next; i; i = next) {
            next = i->next;
            if (i->op != IR_DESTROY_ADDR_OP || !next || next->op != IR_DEALLOC_STACK_OP ||
                next->operands[0] != i->operands[0]) continue;
            IrValue *slot = i->operands[0];
            IrInst *a = slot->def;
            if (!a || a->op != IR_ALLOC_STACK_OP || slot->uses != 3 || slot->id >= vc ||
                pinned[slot->id] || !a->next) continue;
            IrInst *init = a->next;
            IrValue *source = slot;
            if (init->op == IR_COPY_ADDR_OP && init->operands[1] == slot && init->at.flags == IR_F_INIT)
                source = init->operands[0];
            else if (init->op != IR_INJECT_ENUM_ADDR_OP || init->operands[0] != slot) continue;
            if (!source->def || source->def->op != IR_ALLOC_STACK_OP ||
                !source->def->next || source->def->next->op != IR_INJECT_ENUM_ADDR_OP) continue;
            if (!tags) tags = private_enum_tags(f, arena);
            const Dcl *tag = tags[source->id];
            const DclParam *params;
            uint32_t count;
            if (!tag || tag->kind != DCL_CASE || !tag->parent || tag->parent->kind != DCL_ENUM ||
                (tag->flags | tag->parent->flags) & (DCL_F_INDIRECT | DCL_F_NONCOPYABLE) ||
                !dcl_params(f->module->cx, tag, &params, &count) || count) continue;
            IrInst *pop = next;
            next = pop->next;
            ir_remove(pop);
            ir_remove(i);
            ir_remove(init);
            ir_remove(a);
            changed = true;
        }
    }
    return changed;
}

bool ir_opt_cfg_temp_rvalue_elim(IrModule *m, IrFunc *f, Arena *arena) {
    if (!f || f->is_declaration || f->refused || !f->blocks.count || !f->value_count)
        return false;

    bool has_copy = false, has_alloc = false, has_pa = false, changed = false;
    for (uint32_t b = 0; b < f->blocks.count; b++) {
        for (IrInst *i = f->blocks.items[b]->first; i; i = i->next) {
            if (i->op == IR_LOAD_OP) {
                IrInst *borrow = borrow_tuple_argument(m, f, i);
                if (borrow) { i = borrow; changed = true; }
            } else if (i->op == IR_COPY_ADDR_OP) has_copy = true;
            else if (i->op == IR_ALLOC_STACK_OP) has_alloc = true;
            else if (i->op == IR_PARTIAL_APPLY_OP && (i->at.flags & IR_F_ON_STACK)) has_pa = true;
        }
    }
    if (!has_copy && !has_alloc && !has_pa) return changed;

    uint32_t vc = f->value_count;
    bool *pinned = build_pinned_values(f, arena);
    bool *non_esc = (has_copy || has_alloc) ? compute_non_escaping_stacks(f, arena) : NULL;

    /* Pass A: Self-copy elimination on non-escaping trivial alloc_stack. */
    if (has_copy) for (uint32_t b = 0; b < f->blocks.count; b++) {
        for (IrInst *i = f->blocks.items[b]->first; i;) {
            IrInst *next = i->next;
            if (i->op == IR_COPY_ADDR_OP && i->operand_count == 2 &&
                i->operands[0] == i->operands[1]) {
                AddrKey ak;
                addr_classify(f, non_esc, i->operands[0], &ak);
                if (key_is_local(&ak) &&
                    !((i->at.flags & IR_F_TAKE) || (i->at.flags & IR_F_INIT))) {
                    ir_remove(i);
                    changed = true;
                }
            }
            i = next;
        }
    }

    /* Pass B: Single-store + single-copy_addr on non-escaping alloc_stack:
     *   %tmp = alloc_stack $T
     *   store %v to [init|trivial] %tmp
     *   copy_addr [take] %tmp to [init|assign|trivial] %dst
     *   dealloc_stack %tmp
     * -> store %v to [init|assign|trivial] %dst (at the exact copy_addr point!) */
    if (has_copy) for (uint32_t b = 0; b < f->blocks.count; b++) {
        for (IrInst *i = f->blocks.items[b]->first; i;) {
            IrInst *next = i->next;
            if (i->op != IR_COPY_ADDR_OP || i->operand_count != 2) {
                i = next;
                continue;
            }
            IrValue *src = i->operands[0];
            IrValue *dst = i->operands[1];
            if (src == dst || !src->def || src->def->op != IR_ALLOC_STACK_OP ||
                src->id >= vc || !non_esc[src->id] || pinned[src->id]) {
                i = next;
                continue;
            }
            if (forward_result_copy(f, i)) {
                changed = true;
                i = next;
                continue;
            }
            uint32_t stores = 0, copies = 0;
            IrInst *st = NULL, *cp = NULL;
            if (!slot_only_simple_uses(f, src, &stores, &st, &copies, &cp) ||
                stores != 1 || copies != 1 || cp != i || !st || st->block != i->block) {
                i = next;
                continue;
            }
            /* Check `st` precedes `i` and nothing between them interferes. */
            bool is_triv = (st->at.flags & IR_F_TRIVIAL) && st->operands[0]->own == IR_NONE;
            bool precedes = false;
            bool clean_between = true;
            for (const IrInst *cur = st->next; cur; cur = cur->next) {
                if (cur == i) {
                    precedes = true;
                    break;
                }
                if (!is_triv && !is_benign_between(cur)) {
                    clean_between = false;
                    break;
                }
            }
            if (!precedes || !clean_between) {
                i = next;
                continue;
            }
            /* For non-trivial values, require exact [init] + [take] pairing so
             * ownership transfers cleanly with zero retain/release change. */
            if (!is_triv) {
                if (!(st->at.flags & IR_F_INIT) || !(i->at.flags & IR_F_TAKE)) {
                    i = next;
                    continue;
                }
            }
            uint32_t store_flags = 0;
            if (is_triv) {
                store_flags = IR_F_TRIVIAL;
            } else {
                store_flags = (i->at.flags & IR_F_INIT) ? IR_F_INIT : IR_F_ASSIGN;
            }
            IrValue *val = st->operands[0];
            IrValue *ops[2] = {val, dst};
            IrAttrs at = {.flags = store_flags};
            if (!ir_insert_before(i, IR_STORE_OP, ops, 2, &at, NULL, 0)) {
                i = next;
                continue;
            }
            /* Removing `i` and `st` transfers ownership of `val` directly to the
             * new store (net use count of `val` unchanged: +1 new store, -1 old store). */
            ir_remove(i);
            ir_remove(st);
            changed = true;
            i = next;
        }
    }

    if (has_pa) changed |= cleanup_dead_partial_apply_on_stack(m, f, pinned, vc, arena);
    if (has_alloc) {
        changed |= cleanup_dead_alloc_stacks(m, f, non_esc, pinned, vc, arena);
        if (m->cx->options && m->cx->options->optimize == ONE_LEVEL_SPEED && !m->cx->options->debug_variables)
            changed |= drop_empty_case_copies(f, pinned, vc, arena);
        changed |= forward_join_slots(m, f, pinned, vc, arena);
    }
    return changed;
}

/* =========================================================================
 * Pass 4: SimplifyCFG
 * ========================================================================= */

static bool try_match_forwarder(const IrFunc *f, const IrBlock *b, const bool *pinned_block,
                                Arena *arena, IrBlock **dest_out,
                                IrValue ***args_out, int32_t **param_map_out,
                                uint32_t *count_out) {
    if (!b || b == f->blocks.items[0] || pinned_block[b->id]) return false;
    if (!b->first || b->first != b->last || b->first->op != IR_BR_OP ||
        b->first->at.succ_count != 1) {
        return false;
    }
    const IrInst *br = b->first;
    IrBlock *dest = br->at.succs[0].block;
    if (!dest || dest == b) return false;
    uint32_t n = br->at.succs[0].count;
    uint32_t np = b->params.count;

    /* For owned block params, require each is forwarded exactly once so no
     * ownership leak or double-consume can occur across multi-pred forwarding. */
    uint32_t *param_use = np ? ONE_NEW_N(arena, uint32_t, np) : NULL;
    int32_t *pmap = n ? ONE_NEW_N(arena, int32_t, n) : NULL;
    IrValue **fixed = n ? ONE_NEW_N(arena, IrValue *, n) : NULL;

    for (uint32_t k = 0; k < n; k++) {
        IrValue *arg = br->operands[br->at.succs[0].first + k];
        int32_t pidx = -1;
        for (uint32_t p = 0; p < np; p++) {
            if (b->params.items[p] == arg) {
                pidx = (int32_t)p;
                param_use[p]++;
                break;
            }
        }
        if (pidx >= 0) {
            pmap[k] = pidx;
            fixed[k] = NULL;
        } else {
            /* Non-param forwarded value must be trivial (no ownership duplication). */
            if (arg->own != IR_NONE) return false;
            pmap[k] = -1;
            fixed[k] = arg;
        }
    }
    for (uint32_t p = 0; p < np; p++) {
        /* Reject if any block param is used outside the trampoline's `br`
         * (e.g. used directly by a dominated successor block). */
        if (b->params.items[p]->uses != param_use[p]) return false;
        if (b->params.items[p]->own != IR_NONE && param_use[p] != 1u) return false;
    }
    *dest_out = dest;
    *args_out = fixed;
    *param_map_out = pmap;
    *count_out = n;
    return true;
}

static bool simplify_empty_trampolines(IrFunc *f, Arena *arena) {
    if (f->blocks.count < 2) return false;
    bool *pinned_block = build_pinned_blocks(f, arena);
    uint32_t bcap = f->block_count ? f->block_count : 1;
    IrBlock **dest = ONE_NEW_N(arena, IrBlock *, bcap);
    IrValue ***fixed = ONE_NEW_N(arena, IrValue **, bcap);
    int32_t **pmap = ONE_NEW_N(arena, int32_t *, bcap);
    uint32_t *fcount = ONE_NEW_N(arena, uint32_t, bcap);
    bool any = false;

    for (uint32_t b = 1; b < f->blocks.count; b++) {
        IrBlock *bb = f->blocks.items[b];
        if (try_match_forwarder(f, bb, pinned_block, arena,
                                &dest[bb->id], &fixed[bb->id], &pmap[bb->id], &fcount[bb->id])) {
            any = true;
        }
    }
    if (!any) return false;

    Arena *perma = f->module->cx->arena;
    bool changed = false;
    for (uint32_t b = 0; b < f->blocks.count; b++) {
        IrBlock *bb = f->blocks.items[b];
        IrInst *term = bb->last;
        if (!term || !term->at.succ_count) continue;
        bool is_plain_term = (term->op == IR_BR_OP || term->op == IR_COND_BR_OP ||
                              term->op == IR_SWITCH_VALUE_OP || term->op == IR_SWITCH_ENUM_ADDR_OP);
        uint32_t own_ops = ir_own_operands(term);
        bool term_changed = false;

        /* Pre-snapshot original edge args when any edge rewrites with arg change. */
        for (uint32_t s = 0; s < term->at.succ_count; s++) {
            IrSucc *edge = &term->at.succs[s];
            IrBlock *cur = edge->block;
            if (!cur || cur->id >= bcap || !dest[cur->id]) continue;

            if (edge->count == 0 && fcount[cur->id] == 0 && cur->params.count == 0) {
                IrBlock *target = cur;
                for (uint32_t steps = 0; steps < f->block_count && target &&
                     target->id < bcap && dest[target->id] && fcount[target->id] == 0 &&
                     target->params.count == 0; steps++) {
                    IrBlock *nxt = dest[target->id];
                    if (nxt == cur || nxt == target) break;
                    target = nxt;
                }
                if (target && target != cur) {
                    edge->block = target;
                    term_changed = true;
                }
                continue;
            }

            if (!is_plain_term || dest[cur->id] == cur || edge->count != cur->params.count) continue;
            /* Only rewrite if the edge's own counts match and no other arg changes. */
            if (fcount[cur->id] == edge->count) {
                bool needs_rebuild = false;
                for (uint32_t k = 0; k < fcount[cur->id]; k++) {
                    if (pmap[cur->id][k] != (int32_t)k) {
                        needs_rebuild = true;
                        break;
                    }
                }
                if (!needs_rebuild) {
                    edge->block = dest[cur->id];
                    term_changed = true;
                    continue;
                }
            }
            /* Rebuild term operand array safely in perma arena. */
            uint32_t new_total = own_ops;
            for (uint32_t j = 0; j < term->at.succ_count; j++) {
                new_total += (j == s) ? fcount[cur->id] : term->at.succs[j].count;
            }
            IrValue **new_ops = new_total ? ONE_NEW_N(perma, IrValue *, new_total) : NULL;
            uint32_t pos = 0;
            for (uint32_t k = 0; k < own_ops; k++) new_ops[pos++] = term->operands[k];

            uint32_t old_edge_first = edge->first;
            for (uint32_t j = 0; j < term->at.succ_count; j++) {
                IrSucc *ej = &term->at.succs[j];
                uint32_t old_first = ej->first;
                uint32_t old_cnt = ej->count;
                ej->first = pos;
                if (j == s) {
                    uint32_t fc = fcount[cur->id];
                    for (uint32_t k = 0; k < fc; k++) {
                        int32_t pidx = pmap[cur->id][k];
                        new_ops[pos++] = pidx >= 0 ? term->operands[old_edge_first + (uint32_t)pidx]
                                                   : fixed[cur->id][k];
                    }
                    ej->count = fc;
                    ej->block = dest[cur->id];
                } else {
                    for (uint32_t k = 0; k < old_cnt; k++) new_ops[pos++] = term->operands[old_first + k];
                }
            }
            /* Update use counts accurately. */
            for (uint32_t k = 0; k < term->operand_count; k++) {
                if (term->operands[k]->uses) term->operands[k]->uses--;
            }
            for (uint32_t k = 0; k < new_total; k++) new_ops[k]->uses++;
            term->operands = new_ops;
            term->operand_count = new_total;
            term_changed = true;
            /* Restart succ scan for this term since operand layout shifted. */
            break;
        }
        if (term_changed) changed = true;
    }

    if (changed) {
        ir_preds(f);
        ir_opt_cfg_remove_unreachable(f, arena);
    }
    return changed;
}

/* Keep differences modulo the address width. A conversion between word
 * and integer representations of equal width does not change the bits. */
static const IrValue *word_index(const IrValue *v) {
    uint32_t bits;
    if (v->is_addr || v->own != IR_NONE || !scalar_int_bits(v->ty, &bits) || bits != 64) return NULL;
    const IrInst *d = v->def;
    if (d && d->op == IR_BUILTIN_OP && d->operand_count == 1) {
        IrBuiltin id = ir_find_builtin(d->at.text);
        const IrValue *x = d->operands[0];
        if ((id == IR_BI_TRUNC_OR || id == IR_BI_ZEXT_OR || id == IR_BI_SEXT_OR) &&
            !x->is_addr && x->own == IR_NONE && scalar_int_bits(x->ty, &bits) && bits == 64)
            return x;
    }
    return v;
}

static bool index_difference(const IrValue *a, const IrValue *b, uint64_t *delta) {
    a = word_index(a);
    b = word_index(b);
    if (!a || !b || a->ty != b->ty) return false;
    for (unsigned k = 0; k < 2; ++k) {
        const IrInst *op = (k ? b : a)->def;
        const IrValue *base = k ? a : b;
        if (!op || op->op != IR_BUILTIN_OP || op->operand_count != 2) continue;
        IrBuiltin id = ir_find_builtin(op->at.text);
        if (id != IR_BI_ADD && id != IR_BI_SUB) continue;
        unsigned x = id == IR_BI_ADD && op->operands[1] == base;
        const IrValue *c = op->operands[1 - x];
        if (op->operands[x] != base || c->ty != base->ty || !get_int_const(c, delta, NULL)) continue;
        if ((id == IR_BI_SUB) != (k != 0)) *delta = 0 - *delta;
        return true;
    }
    return false;
}

static const IrInst *pointer_index(const IrValue *v) {
    const IrInst *p = v->def;
    if (!p || p->op != IR_ADDRESS_TO_POINTER_OP) return NULL;
    const IrInst *d = p->operands[0]->def;
    return d && d->op == IR_INDEX_ADDR_OP ? d : NULL;
}

/* In the false arm of p < q, the unsigned distance p - q is exact.
 * If that distance covers the entire span, p >= q + span even when
 * the end address wraps. Both tests must have the same true edge. */
static bool outside_index_span(IrFunc *f, IrInst *term, const IrInst *lo) {
    if (term->operand_count != 1 || !sv_eq_cstr(lo->at.text, "cmp_ult_RawPointer")) return false;
    IrBlock *bb = term->at.succs[1].block;
    IrInst *next = bb->last;
    if (bb == term->block || bb->params.count || !next || next->op != IR_COND_BR_OP ||
        next->operand_count != 1 || next->at.number != IR_OPEN ||
        next->at.succs[0].block != term->at.succs[0].block) return false;
    const IrInst *hi = next->operands[0]->def;
    if (!hi || hi->op != IR_BUILTIN_OP || hi->operand_count != 2 ||
        !sv_eq_cstr(hi->at.text, "cmp_uge_RawPointer") || hi->operands[0] != lo->operands[0]) return false;
    const IrInst *p = pointer_index(lo->operands[0]), *q = pointer_index(lo->operands[1]);
    const IrInst *end = pointer_index(hi->operands[1]);
    if (!p || !q || !end || p->operands[0] != q->operands[0]) return false;
    const IrValue *start = end->operands[0];
    const IrInst *cast = NULL;
    if (start != q->results[0]) {
        cast = start->def;
        if (start->ty != q->results[0]->ty || !cast || cast->op != IR_POINTER_TO_ADDRESS_OP ||
            cast->operands[0] != lo->operands[1]) return false;
    }
    for (IrInst *i = bb->first; i != next; i = i->next)
        if (i != hi && i != hi->operands[1]->def && i != end && i != cast &&
            i->op != IR_INTEGER_LITERAL_OP) return false;
    uint64_t delta, count;
    uint32_t bits;
    if (!get_int_const(end->operands[1], &count, &bits) || bits != 64 || !count ||
        !index_difference(p->operands[1], q->operands[1], &delta)) return false;
    const TlInfo *t = tl_info(f->module->cx, p->operands[0]->ty, f->generics);
    return t && t->fixed && t->is.known && t->stride && count <= INT64_MAX / t->stride &&
           delta * t->stride >= count * t->stride;
}

static int fold_index_test(IrFunc *f, IrInst *term) {
    const IrInst *cmp = term->operands[0]->def;
    if (!cmp || cmp->op != IR_BUILTIN_OP || cmp->operand_count != 2 || term->at.number != IR_OPEN)
        return -1;
    if (outside_index_span(f, term, cmp)) return 0;
    if (sv_starts_with_cstr(cmp->at.text, "cmp_eq_") || sv_starts_with_cstr(cmp->at.text, "cmp_ne_")) {
        uint64_t delta;
        if (index_difference(cmp->operands[0], cmp->operands[1], &delta))
            return (delta == 0) == sv_starts_with_cstr(cmp->at.text, "cmp_eq_") ? 0 : 1;
    }
    return -1;
}

static bool simplify_fold_terminators(IrFunc *f, Arena *arena) {
    bool changed = false;
    for (uint32_t b = 0; b < f->blocks.count; b++) {
        IrInst *term = f->blocks.items[b]->last;
        if (!term) continue;
        if (term->op == IR_COND_BR_OP && term->at.succ_count == 2) {
            uint64_t cond = 0;
            int taken = -1;
            if (get_int_const(term->operands[0], &cond, NULL)) {
                taken = (cond & 1u) ? 0 : 1;
            } else if (same_edge_args(term, &term->at.succs[0], &term->at.succs[1])) {
                taken = 0;
            } else taken = fold_index_test(f, term);
            if (taken >= 0) {
                const IrSucc *s = &term->at.succs[taken];
                replace_term_with_br(f, term, s->block,
                                     term->operands + s->first, s->count);
                changed = true;
            }
        } else if (term->op == IR_SWITCH_VALUE_OP && term->at.succ_count >= 1 &&
                   term->at.case_count == term->at.succ_count) {
            /* All targets + args identical -> br. */
            bool all_same = true;
            for (uint32_t s = 1; s < term->at.succ_count; s++) {
                if (!same_edge_args(term, &term->at.succs[0], &term->at.succs[s])) {
                    all_same = false;
                    break;
                }
            }
            if (all_same) {
                const IrSucc *s = &term->at.succs[0];
                replace_term_with_br(f, term, s->block,
                                     term->operands + s->first, s->count);
                changed = true;
                continue;
            }
            /* Constant discriminator -> br to matching case or default. */
            uint64_t val = 0;
            uint32_t bits = 0;
            if (get_int_const(term->operands[0], &val, &bits)) {
                int match = -1, def = -1;
                uint64_t mask = width_mask(bits);
                for (uint32_t c = 0; c < term->at.case_count; c++) {
                    if (term->at.cases[c].is_default) def = (int)c;
                    else if ((term->at.cases[c].number & mask) == val) {
                        match = (int)c;
                        break;
                    }
                }
                int pick = match >= 0 ? match : def;
                if (pick >= 0) {
                    const IrSucc *s = &term->at.succs[pick];
                    replace_term_with_br(f, term, s->block,
                                         term->operands + s->first, s->count);
                    changed = true;
                }
            }
        }
    }
    if (changed) {
        ir_preds(f);
        ir_opt_cfg_remove_unreachable(f, arena);
    }
    return changed;
}

static bool simplify_merge_blocks(IrFunc *f, Arena *arena) {
    if (f->blocks.count < 2) return false;
    bool changed = false;
    uint32_t bc = f->block_count ? f->block_count : 1;
    ir_preds(f);
    bool *pinned_block = build_pinned_blocks(f, arena);
    bool *dead = ONE_NEW_N(arena, bool, bc);
    ReplList rl = {0};
    for (uint32_t b = 0; b < f->blocks.count; b++) {
        IrBlock *pred = f->blocks.items[b];
        if (pred->id >= bc || dead[pred->id]) continue;
        for (;;) {
            IrInst *term = pred->last;
            if (!term || term->op != IR_BR_OP || term->at.succ_count != 1) break;
            IrBlock *succ = term->at.succs[0].block;
            if (!succ || succ == pred || succ == f->blocks.items[0]) break;
            if (succ->id >= bc || dead[succ->id] || pinned_block[succ->id]) break;
            if (succ->preds.count != 1 || succ->preds.items[0] != pred) break;
            if (succ->params.count != term->at.succs[0].count) break;
            bool own_match = true;
            for (uint32_t p = 0; p < succ->params.count; p++) {
                const IrValue *arg = term->operands[term->at.succs[0].first + p];
                if (!arg || arg->own != succ->params.items[p]->own) {
                    own_match = false;
                    break;
                }
            }
            if (!own_match) break;

            /* Queue succ's block params -> br edge arguments; apply once after all merges. */
            if (succ->params.count > 0) {
                for (uint32_t p = 0; p < succ->params.count; p++) {
                    repl_add(arena, &rl, succ->params.items[p],
                             term->operands[term->at.succs[0].first + p]);
                }
                succ->params.count = 0;
            }
            /* Remove `br succ(...)` and splice succ's instructions onto pred. */
            ir_remove(term);
            IrInst *first_s = succ->first;
            IrInst *last_s = succ->last;
            if (first_s) {
                for (IrInst *i = first_s; i; i = i->next) {
                    i->block = pred;
                    for (uint32_t r = 0; r < i->result_count; r++) {
                        i->results[r]->block = pred;
                    }
                }
                first_s->prev = pred->last;
                if (pred->last) pred->last->next = first_s;
                else pred->first = first_s;
                pred->last = last_s;
                succ->first = succ->last = NULL;
            }
            /* Redirect successor pred lists from succ to pred so chains keep merging. */
            if (pred->last) {
                for (uint32_t s = 0; s < pred->last->at.succ_count; s++) {
                    IrBlock *dst = pred->last->at.succs[s].block;
                    if (!dst) continue;
                    for (uint32_t p = 0; p < dst->preds.count; p++) {
                        if (dst->preds.items[p] == succ) dst->preds.items[p] = pred;
                    }
                }
            }
            dead[succ->id] = true;
            changed = true;
        }
    }
    if (changed) {
        if (rl.old_v.count) (void)repl_apply(f, arena, &rl);
        ir_preds(f);
        ir_opt_cfg_remove_unreachable(f, arena);
    }
    return changed;
}

static bool block_has_only_literals_and_br(const IrBlock *b, IrBlock **dest_out,
                                           IrValue **val_out) {
    if (!b || !b->last || b->last->op != IR_BR_OP || b->last->at.succ_count != 1) return false;
    if (b->last->at.succs[0].count != 1 || b->params.count != 0) return false;
    for (const IrInst *i = b->first; i && i != b->last; i = i->next) {
        if (i->op != IR_INTEGER_LITERAL_OP && i->op != IR_FLOAT_LITERAL_OP) return false;
        if (i->result_count != 1 || i->results[0]->own != IR_NONE) return false;
    }
    IrValue *v = b->last->operands[b->last->at.succs[0].first];
    if (!v || v->is_addr || v->own != IR_NONE) return false;
    /* Any non-literal value must be defined outside b (so it dominates H). */
    if (v->def && v->def->block == b &&
        v->def->op != IR_INTEGER_LITERAL_OP && v->def->op != IR_FLOAT_LITERAL_OP) {
        return false;
    }
    *dest_out = b->last->at.succs[0].block;
    *val_out = v;
    return true;
}

static IrValue *clone_lit_before(IrFunc *f, IrInst *before, const IrValue *v) {
    (void)f;
    if (!v || !v->def || v->def->block == before->block) return (IrValue *)v;
    if (v->def->op != IR_INTEGER_LITERAL_OP && v->def->op != IR_FLOAT_LITERAL_OP) {
        return (IrValue *)v;
    }
    IrInst *lit = ir_insert_before(before, v->def->op, NULL, 0, &v->def->at, NULL, 0);
    return lit && lit->result_count == 1 ? lit->results[0] : NULL;
}

static bool block_defs_only_used_inside(const IrBlock *b, bool ignore_single_param_use);

static bool block_has_pure_i1_and_br(const IrBlock *b, const IrDom *dom, const IrInst *hdr_term,
                                   const IrBlock *hdr, IrBlock **dest_out,
                                   IrValue **val_out, const Ty *box) {
    if (!b || !b->last || b->last->op != IR_BR_OP || b->last->at.succ_count != 1) return false;
    if (b->last->at.succs[0].count != 1 || b->params.count != 0) return false;
    IrValue *v = b->last->operands[b->last->at.succs[0].first];
    if (box) {
        if (!v || v->ty != box || v->is_addr || v->own != IR_NONE || !v->def ||
            v->def->block != b || v->def->op != IR_STRUCT_OP || v->def->operand_count != 1)
            return false;
        v = v->def->operands[0];
    }
    if (!v || v->is_addr || v->own != IR_NONE || !is_i1_ty(v->ty)) return false;

    uint32_t cnt = 0;
    for (const IrInst *i = b->first; i && i != b->last; i = i->next) {
        if (++cnt > 4u) return false;
        if (!is_pure_no_trap_inst(i)) return false;
        /* Only hoist scalar/literal pure ops (no address projections or refs). */
        if (i->op != IR_INTEGER_LITERAL_OP && i->op != IR_BUILTIN_OP &&
            i->op != IR_STRUCT_EXTRACT_OP && i->op != IR_STRUCT_OP) {
            return false;
        }
        for (uint32_t n = 0; n < i->operand_count; n++) {
            const IrValue *op = i->operands[n];
            const IrBlock *db = op->def ? op->def->block : op->block;
            if (db == b) continue;
            if (db == hdr || value_dominates(dom, op, hdr_term)) continue;
            return false;
        }
    }
    const IrBlock *vdb = v->def ? v->def->block : v->block;
    if (vdb != b && !value_dominates(dom, v, hdr_term)) return false;
    if (!block_defs_only_used_inside(b, true)) return false;
    *dest_out = b->last->at.succs[0].block;
    *val_out = v;
    return true;
}

static bool hoist_pure_block_before(IrBlock *src, IrBlock *dst, IrInst *before) {
    IrInst *first = src->first;
    IrInst *last = src->last;
    if (!first || first == last) return true;
    for (IrInst *i = first; i && i != last;) {
        IrInst *next = i->next;
        /* Unlink from src. */
        if (i->prev) i->prev->next = i->next;
        else src->first = i->next;
        if (i->next) i->next->prev = i->prev;
        /* Link before `before` in dst. */
        i->block = dst;
        i->prev = before->prev;
        i->next = before;
        if (before->prev) before->prev->next = i;
        else dst->first = i;
        before->prev = i;
        for (uint32_t r = 0; r < i->result_count; r++) {
            i->results[r]->block = dst;
        }
        i = next;
    }
    return true;
}

static bool is_single_field_int_ty(OneCx *cx, const Ty *ty, uint32_t *bits_out,
                                   const Ty **builtin_out, const Dcl **field_out);

/* Keep range checks visible to induction analysis. Two projections
 * from the same stored value can check the same index even before CSE. */
static bool shared_comparison_input(const IrInst *first, const IrInst *second) {
    for (unsigned j = 0; j < first->operand_count; ++j) {
        const IrValue *x = first->operands[j];
        if (x->def && x->def->op == IR_INTEGER_LITERAL_OP) continue;
        for (unsigned k = 0; k < second->operand_count; ++k) {
            const IrValue *y = second->operands[k];
            if (x == y || (x->def && y->def && x->def->op == IR_STRUCT_EXTRACT_OP &&
                           y->def->op == IR_STRUCT_EXTRACT_OP && x->def->at.decl == y->def->at.decl &&
                           x->def->operands[0] == y->def->operands[0])) return true;
        }
    }
    return false;
}

/* A short-circuit edge may forward the tested value itself, including
 * through a one-field wrapper. Only speculate a small integer predicate.
 * Preserve any other incoming edges by passing the result to the join. */
static bool fold_forwarded_condition(IrFunc *f, IrInst *term, const IrDom *dom, const bool *pinned) {
    if (term->op != IR_COND_BR_OP || term->at.number != IR_OPEN || term->operand_count != 2 ||
        term->at.succ_count != 2 || !is_i1_ty(term->operands[0]->ty)) return false;
    unsigned direct = term->at.succs[0].count ? 0 : 1;
    const IrSucc *edge = &term->at.succs[direct];
    IrBlock *rhs = term->at.succs[1 - direct].block, *join = edge->block, *hdr = term->block;
    if (edge->count != 1 || term->at.succs[1 - direct].count || rhs == hdr || join == hdr ||
        rhs == join || pinned[rhs->id] || rhs->preds.count != 1 || rhs->preds.items[0] != hdr ||
        !rhs->last || rhs->last->op != IR_BR_OP || rhs->last->at.succs[0].block != join) return false;
    IrValue *cond = term->operands[0], *forward = term->operands[edge->first];
    const Ty *box = NULL;
    IrInst *left = cond->def;
    if (forward != cond) {
        IrInst *pack = forward->def;
        const Dcl *field;
        uint32_t bits;
        if (!pack || pack->op != IR_STRUCT_OP || pack->operand_count != 1 ||
            forward->is_addr || forward->own != IR_NONE ||
            !is_single_field_int_ty(f->module->cx, forward->ty, &bits, NULL, &field) ||
            !field || bits != 1) return false;
        if (pack->operands[0] != cond &&
            (!left || left->op != IR_STRUCT_EXTRACT_OP || left->operands[0] != forward ||
             left->at.decl != field)) return false;
        left = pack->operands[0]->def;
        box = forward->ty;
    }
    /* Chain comparisons in flags. Keep the branch if the left-hand side
     * is already a materialized boolean that can skip the comparison. */
    if (!left || left->op != IR_BUILTIN_OP || left->block != hdr) return false;
    IrBuiltin op = ir_find_builtin(left->at.text);
    if (op != IR_BI_CMP && op != IR_BI_AND && op != IR_BI_OR) return false;
    IrBlock *dest;
    IrValue *v;
    if (!block_has_pure_i1_and_br(rhs, dom, term, hdr, &dest, &v, box) || dest != join ||
        !v->def || v->def->block != rhs || v->def->op != IR_BUILTIN_OP) return false;
    for (IrInst *i = rhs->first; i != rhs->last; i = i->next) {
        if (i->op != IR_BUILTIN_OP) continue;
        uint32_t bits;
        if (i != v->def || ir_find_builtin(i->at.text) != IR_BI_CMP || i->operand_count != 2 ||
            !scalar_int_bits(i->operands[0]->ty, &bits) || (op == IR_BI_CMP && shared_comparison_input(left, i)))
            return false;
    }
    hoist_pure_block_before(rhs, hdr, term);
    IrValue *result = emit_builtin_2(f, term, direct ? "and_Int1" : "or_Int1", cond, v, cond->ty);
    if (!result) return false;
    if (box)
        result = ir_insert_before(term, IR_STRUCT_OP, &result, 1, &(IrAttrs){.ty = box}, NULL, 0)->results[0];
    replace_term_with_br(f, term, join, &result, 1);
    return true;
}

/* A boolean mask often travels alongside an unchanged loop state. Fold
 * the differing argument only, preserving the order of the others. */
static bool fold_mask_diamond(IrFunc *f, IrInst *term, IrBlock *yes, IrBlock *no) {
    IrInst *t = yes->last, *e = no->last;
    if (!t || !e || t->op != IR_BR_OP || e->op != IR_BR_OP ||
        yes->params.count || no->params.count || !is_i1_ty(term->operands[0]->ty) ||
        t->operand_count != e->operand_count || t->operand_count > 8 ||
        t->at.succs[0].block != e->at.succs[0].block) return false;
    IrBlock *join = t->at.succs[0].block;
    if (join == yes || join == no || join == term->block) return false;
    IrInst *st = yes->first, *sf = no->first;
    bool stores = st != t || sf != e;
    if (stores && (st->next != t || sf->next != e || st->op != IR_STORE_OP || sf->op != IR_STORE_OP ||
                   !(st->at.flags & IR_F_TRIVIAL) || st->at.flags != sf->at.flags ||
                   st->operands[1] != sf->operands[1])) return false;
    IrValue *args[8];
    uint32_t pos = UINT32_MAX;
    for (uint32_t k = 0; k < t->operand_count; ++k) {
        IrValue *a = t->operands[k], *b = e->operands[k];
        if (a->own != IR_NONE || b->own != IR_NONE || a->is_addr || b->is_addr || a->ty != b->ty)
            return false;
        args[k] = a;
        if (a == b) continue;
        if (stores || pos != UINT32_MAX) return false;
        pos = k;
    }
    if (!stores && pos == UINT32_MAX) return false;
    IrValue *a = stores ? st->operands[0] : args[pos];
    IrValue *b = stores ? sf->operands[0] : e->operands[pos];
    if (a->ty != b->ty || a->own != IR_NONE || b->own != IR_NONE) return false;
    const Ty *ty = a->ty;
    if (a->def && b->def && a->def->op == IR_STRUCT_OP && b->def->op == IR_STRUCT_OP &&
        a->def->operand_count == 1 && b->def->operand_count == 1) {
        a = a->def->operands[0];
        b = b->def->operands[0];
    }
    uint32_t bits;
    uint64_t x, y;
    if (a->ty != b->ty || !get_int_const(a, &x, &bits) || !get_int_const(b, &y, NULL) ||
        (bits != 8 && bits != 16 && bits != 32 && bits != 64) || (x != 0 && y != 0) ||
        (x + y != width_mask(bits) && x + y != 1)) return false;
    IrValue *cond = term->operands[0];
    if (x == 0) {
        IrValue *one = emit_int_const(f, term, cond->ty, 1, 1);
        cond = emit_builtin_2(f, term, "xor_Int1", cond, one, cond->ty);
    }
    char name[32];
    snprintf(name, sizeof name, "%cext_Int1_Int%u", x + y == 1 ? 'z' : 's', bits);
    IrValue *v = emit_builtin_1(f, term, name, cond, a->ty);
    if (ty != a->ty)
        v = ir_insert_before(term, IR_STRUCT_OP, &v, 1, &(IrAttrs){.ty = ty}, NULL, 0)->results[0];
    if (stores)
        ir_insert_before(term, IR_STORE_OP, (IrValue *[]){v, st->operands[1]}, 2, &st->at, NULL, 0);
    else
        args[pos] = v;
    replace_term_with_br(f, term, join, args, t->operand_count);
    return true;
}

static bool simplify_diamond_to_select(IrFunc *f, Arena *arena) {
    if (f->blocks.count < 3) return false;
    const OneOptions *opt = f->module->cx->options;
    bool forward = opt && opt->optimize == ONE_LEVEL_SPEED && !opt->debug_variables;
    bool changed = false;
    ir_preds(f);
    bool *pinned_block = build_pinned_blocks(f, arena);
    IrDom *dom = ir_dom(f, arena);

    for (uint32_t b = 0; b < f->blocks.count; b++) {
        IrBlock *hdr = f->blocks.items[b];
        IrInst *term = hdr->last;
        if (!term) continue;

        if (forward && fold_forwarded_condition(f, term, dom, pinned_block)) {
            changed = true;
            continue;
        }

        /* Case 1: cond_br %c, %T, %F -> br %J(%sel) for Int1 / Int8..Int64 / equal vals,
         * and short-circuit && / || diamonds where one arm is a const Int1 and the other
         * computes a small pure no-trap Int1 expression. */
        if (term->op == IR_COND_BR_OP && term->at.succ_count == 2 &&
            term->at.succs[0].count == 0 && term->at.succs[1].count == 0) {
            IrBlock *tb = term->at.succs[0].block;
            IrBlock *fb = term->at.succs[1].block;
            if (!tb || !fb || tb == fb || tb == hdr || fb == hdr) continue;
            if (pinned_block[tb->id] || pinned_block[fb->id]) continue;
            if (tb->preds.count != 1 || tb->preds.items[0] != hdr) continue;
            if (fb->preds.count != 1 || fb->preds.items[0] != hdr) continue;

            if (fold_mask_diamond(f, term, tb, fb)) {
                changed = true;
                continue;
            }

            IrBlock *jt = NULL, *jf = NULL;
            IrValue *tv = NULL, *fv = NULL;
            bool t_lit = block_has_only_literals_and_br(tb, &jt, &tv);
            bool f_lit = block_has_only_literals_and_br(fb, &jf, &fv);

            /* Case 1b: short-circuit pure Int1 diamond (e.g. `a && (x > 0)`). */
            if (t_lit != f_lit && is_i1_ty(term->operands[0]->ty)) {
                uint64_t kc = 0;
                IrValue *cond = term->operands[0];
                if (f_lit && get_int_const(fv, &kc, NULL) && is_i1_ty(fv->ty) &&
                    block_has_pure_i1_and_br(tb, dom, term, hdr, &jt, &tv, NULL) &&
                    jt == jf && jt && jt != tb && jt != fb && jt != hdr) {
                    (void)hoist_pure_block_before(tb, hdr, term);
                    IrValue *sel = NULL;
                    if ((kc & 1u) == 0u) {
                        /* cond ? rhs : 0  ==>  cond & rhs */
                        sel = emit_builtin_2(f, term, "and_Int1", cond, tv, cond->ty);
                    } else {
                        /* cond ? rhs : 1  ==>  (~cond) | rhs */
                        IrValue *one = emit_int_const(f, term, cond->ty, 1u, 1u);
                        IrValue *nc = one ? emit_builtin_2(f, term, "xor_Int1", cond, one, cond->ty) : NULL;
                        sel = nc ? emit_builtin_2(f, term, "or_Int1", nc, tv, cond->ty) : NULL;
                    }
                    if (sel) {
                        replace_term_with_br(f, term, jt, &sel, 1);
                        changed = true;
                        continue;
                    }
                } else if (t_lit && get_int_const(tv, &kc, NULL) && is_i1_ty(tv->ty) &&
                           block_has_pure_i1_and_br(fb, dom, term, hdr, &jf, &fv, NULL) &&
                           jt == jf && jt && jt != tb && jt != fb && jt != hdr) {
                    (void)hoist_pure_block_before(fb, hdr, term);
                    IrValue *sel = NULL;
                    if ((kc & 1u) == 1u) {
                        /* cond ? 1 : rhs  ==>  cond | rhs */
                        sel = emit_builtin_2(f, term, "or_Int1", cond, fv, cond->ty);
                    } else {
                        /* cond ? 0 : rhs  ==>  (~cond) & rhs */
                        IrValue *one = emit_int_const(f, term, cond->ty, 1u, 1u);
                        IrValue *nc = one ? emit_builtin_2(f, term, "xor_Int1", cond, one, cond->ty) : NULL;
                        sel = nc ? emit_builtin_2(f, term, "and_Int1", nc, fv, cond->ty) : NULL;
                    }
                    if (sel) {
                        replace_term_with_br(f, term, jt, &sel, 1);
                        changed = true;
                        continue;
                    }
                }
            }

            if (!t_lit || !f_lit) {
                continue;
            }
            if (jt != jf || !jt || jt == tb || jt == fb || jt == hdr) continue;
            if (tv->ty != fv->ty) continue;
            IrValue *cond = term->operands[0];
            if (!is_i1_ty(cond->ty)) continue;

            IrValue *sel = NULL;
            uint64_t tc = 0, fc = 0;
            bool ht = get_int_const(tv, &tc, NULL);
            bool hf = get_int_const(fv, &fc, NULL);
            uint32_t bits = 0;

            if (tv == fv || (ht && hf && tc == fc)) {
                sel = (tv->def && (tv->def->block == tb || tv->def->block == fb))
                          ? clone_lit_before(f, term, tv)
                          : tv;
            } else if (scalar_int_bits(tv->ty, &bits)) {
                if (bits == 1u) {
                    if (ht && hf) {
                        if (tc == 0 && fc == 1) {
                            IrValue *one = emit_int_const(f, term, cond->ty, 1u, 1u);
                            sel = one ? emit_builtin_2(f, term, "xor_Int1", cond, one, cond->ty) : NULL;
                        } else {
                            sel = cond;
                        }
                    } else if (ht && tc == 1) {
                        sel = emit_builtin_2(f, term, "or_Int1", cond, fv, cond->ty);
                    } else if (ht && tc == 0) {
                        IrValue *one = emit_int_const(f, term, cond->ty, 1u, 1u);
                        IrValue *nc = one ? emit_builtin_2(f, term, "xor_Int1", cond, one, cond->ty) : NULL;
                        sel = nc ? emit_builtin_2(f, term, "and_Int1", nc, fv, cond->ty) : NULL;
                    } else if (hf && fc == 1) {
                        IrValue *one = emit_int_const(f, term, cond->ty, 1u, 1u);
                        IrValue *nc = one ? emit_builtin_2(f, term, "xor_Int1", cond, one, cond->ty) : NULL;
                        sel = nc ? emit_builtin_2(f, term, "or_Int1", nc, tv, cond->ty) : NULL;
                    } else if (hf && fc == 0) {
                        sel = emit_builtin_2(f, term, "and_Int1", cond, tv, cond->ty);
                    }
                } else if (bits == 8u || bits == 16u || bits == 32u || bits == 64u) {
                    char zext_n[32], sext_n[32], and_n[32], or_n[32], xor_n[32];
                    snprintf(zext_n, sizeof zext_n, "zext_Int1_Int%u", bits);
                    snprintf(sext_n, sizeof sext_n, "sext_Int1_Int%u", bits);
                    snprintf(and_n, sizeof and_n, "and_Int%u", bits);
                    snprintf(or_n, sizeof or_n, "or_Int%u", bits);
                    snprintf(xor_n, sizeof xor_n, "xor_Int%u", bits);
                    uint64_t all1 = width_mask(bits);

                    if (ht && hf && tc == 1u && fc == 0u) {
                        sel = emit_builtin_1(f, term, zext_n, cond, tv->ty);
                    } else if (ht && hf && tc == 0u && fc == 1u) {
                        IrValue *one = emit_int_const(f, term, cond->ty, 1u, 1u);
                        IrValue *nc = one ? emit_builtin_2(f, term, "xor_Int1", cond, one, cond->ty) : NULL;
                        sel = nc ? emit_builtin_1(f, term, zext_n, nc, tv->ty) : NULL;
                    } else if (ht && hf && tc == all1 && fc == 0u) {
                        sel = emit_builtin_1(f, term, sext_n, cond, tv->ty);
                    } else if (ht && hf && tc == 0u && fc == all1) {
                        IrValue *one = emit_int_const(f, term, cond->ty, 1u, 1u);
                        IrValue *nc = one ? emit_builtin_2(f, term, "xor_Int1", cond, one, cond->ty) : NULL;
                        sel = nc ? emit_builtin_1(f, term, sext_n, nc, tv->ty) : NULL;
                    } else {
                        /* General branchless select: (mask & tv) | (~mask & fv). */
                        IrValue *tv_h = clone_lit_before(f, term, tv);
                        IrValue *fv_h = clone_lit_before(f, term, fv);
                        IrValue *mask = emit_builtin_1(f, term, sext_n, cond, tv->ty);
                        IrValue *m1 = emit_int_const(f, term, tv->ty, bits, all1);
                        if (tv_h && fv_h && mask && m1) {
                            IrValue *nmask = emit_builtin_2(f, term, xor_n, mask, m1, tv->ty);
                            IrValue *p1 = emit_builtin_2(f, term, and_n, mask, tv_h, tv->ty);
                            IrValue *p2 = nmask ? emit_builtin_2(f, term, and_n, nmask, fv_h, tv->ty) : NULL;
                            sel = (p1 && p2) ? emit_builtin_2(f, term, or_n, p1, p2, tv->ty) : NULL;
                        }
                    }
                }
            }
            if (!sel) continue;
            replace_term_with_br(f, term, jt, &sel, 1);
            changed = true;
            continue;
        }

        /* Case 2: switch_enum diamond -> select_enum + br %J(%sel). */
        if (term->op == IR_SWITCH_ENUM_OP && term->at.succ_count >= 2 &&
            term->at.case_count == term->at.succ_count && term->operand_count == 1) {
            IrBlock *join = NULL;
            const Ty *res_ty = NULL;
            uint32_t sc = term->at.succ_count;
            IrValue **vals = ONE_NEW_N(arena, IrValue *, sc);
            bool ok = true;
            for (uint32_t s = 0; s < sc; s++) {
                IrBlock *sb = term->at.succs[s].block;
                if (!sb || sb == hdr || pinned_block[sb->id] ||
                    sb->preds.count != 1 || sb->preds.items[0] != hdr ||
                    term->at.succs[s].count != 0) {
                    ok = false;
                    break;
                }
                IrBlock *js = NULL;
                IrValue *vs = NULL;
                if (!block_has_only_literals_and_br(sb, &js, &vs)) {
                    ok = false;
                    break;
                }
                if (s == 0) {
                    join = js;
                    res_ty = vs->ty;
                } else if (js != join || vs->ty != res_ty) {
                    ok = false;
                    break;
                }
                if (js == sb || js == hdr) {
                    ok = false;
                    break;
                }
                vals[s] = vs;
            }
            if (!ok || !join || !res_ty) continue;
            IrValue *enum_v = term->operands[0];
            if (enum_v->own != IR_NONE) continue;
            IrValue **ops = ONE_NEW_N(arena, IrValue *, sc + 1u);
            ops[0] = enum_v;
            for (uint32_t s = 0; s < sc; s++) {
                ops[s + 1u] = clone_lit_before(f, term, vals[s]);
                if (!ops[s + 1u]) {
                    ok = false;
                    break;
                }
            }
            if (!ok) continue;
            IrAttrs sat = {.ty = res_ty, .cases = term->at.cases, .case_count = term->at.case_count};
            IrInst *sel_inst = ir_insert_before(term, IR_SELECT_ENUM_OP, ops, sc + 1u,
                                                &sat, NULL, 0);
            if (!sel_inst || sel_inst->result_count != 1) continue;
            IrValue *sel = sel_inst->results[0];
            replace_term_with_br(f, term, join, &sel, 1);
            changed = true;
        }
    }

    if (changed) {
        ir_preds(f);
        ir_opt_cfg_remove_unreachable(f, arena);
    }
    return changed;
}

static bool simplify_hoist_common_ops(IrFunc *f, Arena *arena) {
    bool changed = false;
    ir_preds(f);
    /* Hoist IrDom outside the block loop; only moving non-terminators keeps it valid. */
    IrDom *dom = NULL;
    for (uint32_t b = 0; b < f->blocks.count; b++) {
        IrBlock *hdr = f->blocks.items[b];
        IrInst *term = hdr->last;
        if (!term || term->at.succ_count < 2) continue;
        if (term->op != IR_COND_BR_OP && term->op != IR_SWITCH_VALUE_OP &&
            term->op != IR_SWITCH_ENUM_OP && term->op != IR_SWITCH_ENUM_ADDR_OP) {
            continue;
        }
        uint32_t sc = term->at.succ_count;
        if (!dom) dom = ir_dom(f, arena);

        for (uint32_t step = 0; step < 8u; step++) {
            IrInst *lead = NULL;
            bool ok = true;
            for (uint32_t s = 0; s < sc; s++) {
                IrBlock *sb = term->at.succs[s].block;
                if (!sb || sb == hdr || sb->preds.count != 1 || sb->preds.items[0] != hdr) {
                    ok = false;
                    break;
                }
                if (!sb->first || sb->first == sb->last) {
                    ok = false;
                    break;
                }
                /* Avoid duplicate successor check aliasing itself. */
                for (uint32_t prev = 0; prev < s; prev++) {
                    if (term->at.succs[prev].block == sb) {
                        ok = false;
                        break;
                    }
                }
                if (!ok) break;
                IrInst *cand = sb->first;
                if (!is_pure_no_trap_inst(cand)) {
                    ok = false;
                    break;
                }
                if (s == 0) {
                    lead = cand;
                    for (uint32_t n = 0; n < lead->operand_count; n++) {
                        if (!value_dominates(dom, lead->operands[n], term)) {
                            ok = false;
                            break;
                        }
                    }
                    if (!ok) break;
                } else if (!inst_same_attrs_and_ops(lead, cand)) {
                    ok = false;
                    break;
                }
            }
            if (!ok || !lead) break;

            /* Hoist `lead` right before `term`, replace all duplicates' results with `lead`'s. */
            ReplList rl = {0};
            ONE_VEC(IrInst *) to_remove = {0};
            for (uint32_t s = 1; s < sc; s++) {
                IrInst *dup = term->at.succs[s].block->first;
                for (uint32_t r = 0; r < dup->result_count; r++) {
                    repl_add(arena, &rl, dup->results[r], lead->results[r]);
                }
                *ONE_PUSH(arena, &to_remove) = dup;
            }
            /* Unlink `lead` from succ[0] and insert before `term`. */
            IrBlock *s0 = term->at.succs[0].block;
            s0->first = lead->next;
            if (lead->next) lead->next->prev = NULL;
            lead->block = hdr;
            lead->prev = term->prev;
            lead->next = term;
            if (term->prev) term->prev->next = lead;
            else hdr->first = lead;
            term->prev = lead;
            for (uint32_t r = 0; r < lead->result_count; r++) lead->results[r]->block = hdr;

            if (rl.old_v.count) (void)repl_apply(f, arena, &rl);
            for (uint32_t k = 0; k < to_remove.count; k++) ir_remove(to_remove.items[k]);
            changed = true;
        }
    }
    return changed;
}

static bool simplify_sink_common_ops(IrFunc *f, Arena *arena) {
    if (f->blocks.count < 3) return false;
    bool changed = false;
    ir_preds(f);
    bool *pinned_block = build_pinned_blocks(f, arena);

    /* Hoist IrDom outside the block loop; only moving non-terminators keeps it valid. */
    IrDom *dom = NULL;
    for (uint32_t b = 1; b < f->blocks.count; b++) {
        IrBlock *join = f->blocks.items[b];
        if (join->preds.count < 2 || !join->first || pinned_block[join->id]) continue;
        uint32_t pc = join->preds.count;
        if (!dom) dom = ir_dom(f, arena);

        /* Sink identical pure tail ops (same operands, results unused or only in join),
         * OR identical trivial tail stores to the exact same dominating address & value. */
        for (uint32_t step = 0; step < 8u; step++) {
            IrInst *tail = NULL;
            bool ok = true;
            for (uint32_t p = 0; p < pc; p++) {
                IrBlock *pb = join->preds.items[p];
                if (!pb || pb == join || !pb->last || pb->last->op != IR_BR_OP ||
                    pb->last->at.succ_count != 1 || pb->last->at.succs[0].block != join) {
                    ok = false;
                    break;
                }
                for (uint32_t prev = 0; prev < p; prev++) {
                    if (join->preds.items[prev] == pb) {
                        ok = false;
                        break;
                    }
                }
                if (!ok) break;
                IrInst *cand = pb->last->prev;
                if (!cand) {
                    ok = false;
                    break;
                }
                bool is_sinkable_store = is_trivial_store(cand);
                bool is_sinkable_pure = is_pure_no_trap_inst(cand) && cand->result_count == 0;
                if (!is_sinkable_store && !is_sinkable_pure) {
                    ok = false;
                    break;
                }
                if (p == 0) {
                    tail = cand;
                    for (uint32_t n = 0; n < tail->operand_count; n++) {
                        if (!value_dominates_block_entry(dom, tail->operands[n], join)) {
                            ok = false;
                            break;
                        }
                    }
                    if (!ok) break;
                } else if (!same_inst_kind_no_ops(tail, cand) ||
                           !inst_same_attrs_and_ops(tail, cand)) {
                    ok = false;
                    break;
                }
            }
            if (!ok || !tail) break;

            /* Move `tail` to start of `join` and remove the copies from other preds. */
            IrInst *jfirst = join->first;
            IrBlock *p0 = join->preds.items[0];
            if (tail->prev) tail->prev->next = tail->next;
            else p0->first = tail->next;
            tail->next->prev = tail->prev;

            tail->block = join;
            tail->prev = NULL;
            tail->next = jfirst;
            jfirst->prev = tail;
            join->first = tail;

            for (uint32_t p = 1; p < pc; p++) {
                ir_remove(join->preds.items[p]->last->prev);
            }
            changed = true;
        }
    }
    return changed;
}

/* Load the two fields at their natural widths when an indexed pair
 * is immediately split. Keep each read at the original memory point,
 * with no intervening operation that could change the second field. */
static IrInst *split_indexed_pair(IrModule *m, IrFunc *f, IrInst *load) {
    if (!is_trivial_load(load)) return NULL;
    IrValue *pair = load->results[0], *src = load->operands[0];
    if (!ty_is(pair->ty, TY_TUPLE) || pair->ty->as.tuple.count != 2 || pair->uses != 2 ||
        !src->def || src->def->op != IR_INDEX_ADDR_OP || src->ty != pair->ty) return NULL;
    IrInst *first = load->next, *second = first ? first->next : NULL;
    if (!second || first->op != IR_TUPLE_EXTRACT_OP || second->op != IR_TUPLE_EXTRACT_OP ||
        first->operands[0] != pair || second->operands[0] != pair || first->at.index == second->at.index)
        return NULL;
    for (IrInst *p = first; p != second->next; p = p->next) {
        const TlInfo *ti = tl_info(m->cx, p->results[0]->ty, f->generics);
        if (!ti || !ti->fixed || !ti->is.known || !ti->is.trivial || ti->is.address_only ||
            ti->addressable || ti->raw_layout || !ti->size || ti->size > 8 || (ti->size & (ti->size - 1)))
            return NULL;
    }
    for (IrInst *p = first; p != second->next; p = p->next) {
        IrInst *field = ir_insert_before(p, IR_TUPLE_ELEMENT_ADDR_OP, &src, 1,
                                          &(IrAttrs){.index = p->at.index}, NULL, 0);
        p->op = IR_LOAD_OP;
        p->at = load->at;
        p->operands[0] = field->results[0];
        ++field->results[0]->uses;
        --pair->uses;
    }
    ir_remove(load);
    return second;
}

bool ir_opt_cfg_simplify(IrModule *m, IrFunc *f, Arena *arena) {
    if (!f || f->is_declaration || f->refused || !f->blocks.count) return false;
    bool changed = false;
    for (uint32_t it = 0; it < CFG_MAX_OPT_ROUNDS; it++) {
        bool round = false;
        round |= simplify_fold_terminators(f, arena);
        round |= simplify_empty_trampolines(f, arena);
        round |= simplify_sink_common_ops(f, arena);
        round |= simplify_diamond_to_select(f, arena);
        round |= simplify_hoist_common_ops(f, arena);
        round |= simplify_merge_blocks(f, arena);
        if (!round) break;
        changed = true;
    }
    if (m && m->cx->options && m->cx->options->optimize == ONE_LEVEL_SPEED &&
        !m->cx->options->debug_variables)
        for (uint32_t k = 0; k < f->blocks.count; ++k)
            for (IrInst *i = f->blocks.items[k]->first; i; i = i->next) {
                if (i->op != IR_LOAD_OP) continue;
                IrInst *last = split_indexed_pair(m, f, i);
                if (last) { i = last; changed = true; }
            }
    return changed;
}

/* =========================================================================
 * Pass 5: General JumpThreading (single-use safe, correlated predicates)
 * ========================================================================= */

typedef struct PredFact {
    IrValue *val;
    bool known_true;
} PredFact;

static bool parse_cmp_pred(StrView text, StrView *pred_out, uint32_t *bits_out) {
    if (!sv_starts_with_cstr(text, "cmp_")) return false;
    StrView rest = sv_make(text.ptr + 4, text.len - 4);
    uint32_t u = 0;
    while (u < rest.len && rest.ptr[u] != '_') u++;
    if (u == 0 || u >= rest.len) return false;
    *pred_out = sv_make(rest.ptr, u);
    StrView ty_s = sv_make(rest.ptr + u + 1, rest.len - u - 1);
    if (!sv_starts_with_cstr(ty_s, "Int")) return false;
    uint32_t bits = 0;
    for (uint32_t k = 3; k < ty_s.len; k++) {
        unsigned d = (unsigned)(ty_s.ptr[k] - '0');
        if (d > 9u || bits > 64u) return false;
        bits = bits * 10u + d;
    }
    if (!bits || bits > 64u) return false;
    *bits_out = bits;
    return true;
}

static bool cmp_implies(StrView p1, uint64_t c1, bool t1,
                        StrView p2, uint64_t c2, uint32_t bits, bool *res_out) {
    uint64_t u1 = c1 & width_mask(bits), u2 = c2 & width_mask(bits);
    int64_t s1 = (int64_t)sign_ext(c1, bits), s2 = (int64_t)sign_ext(c2, bits);

    /* If we know x == c1, we can evaluate ANY comparison of x with c2! */
    bool eq_known = (t1 && sv_eq_cstr(p1, "eq")) || (!t1 && sv_eq_cstr(p1, "ne"));
    if (eq_known) {
        if (sv_eq_cstr(p2, "eq"))  { *res_out = (u1 == u2); return true; }
        if (sv_eq_cstr(p2, "ne"))  { *res_out = (u1 != u2); return true; }
        if (sv_eq_cstr(p2, "slt")) { *res_out = (s1 <  s2); return true; }
        if (sv_eq_cstr(p2, "sle")) { *res_out = (s1 <= s2); return true; }
        if (sv_eq_cstr(p2, "sgt")) { *res_out = (s1 >  s2); return true; }
        if (sv_eq_cstr(p2, "sge")) { *res_out = (s1 >= s2); return true; }
        if (sv_eq_cstr(p2, "ult")) { *res_out = (u1 <  u2); return true; }
        if (sv_eq_cstr(p2, "ule")) { *res_out = (u1 <= u2); return true; }
        if (sv_eq_cstr(p2, "ugt")) { *res_out = (u1 >  u2); return true; }
        if (sv_eq_cstr(p2, "uge")) { *res_out = (u1 >= u2); return true; }
    }
    /* If we know x != c1 and c1 == c2: eq is false, ne is true. */
    bool ne_known = (!t1 && sv_eq_cstr(p1, "eq")) || (t1 && sv_eq_cstr(p1, "ne"));
    if (ne_known && u1 == u2) {
        if (sv_eq_cstr(p2, "eq")) { *res_out = false; return true; }
        if (sv_eq_cstr(p2, "ne")) { *res_out = true; return true; }
    }
    /* Direct match / negation of identical cmp predicates. */
    if (u1 == u2 && sv_same_sv(p1, p2)) {
        *res_out = t1;
        return true;
    }
    return false;
}

static bool unwrap_i1_neg(const IrValue *v, const IrValue **base_out, bool *flip_out) {
    bool flip = false;
    const IrValue *cur = v;
    for (uint32_t d = 0; d < 8 && cur && cur->def; d++) {
        if (cur->def->op == IR_STRUCT_OP && cur->def->operand_count == 1 &&
            is_swift_bool_ty(cur->ty) && is_i1_ty(cur->def->operands[0]->ty)) {
            cur = cur->def->operands[0];
            continue;
        }
        if (cur->def->op == IR_BUILTIN_OP && cur->def->operand_count == 2 &&
            sv_eq_cstr(cur->def->at.text, "xor_Int1")) {
            uint64_t k = 0;
            if (get_int_const(cur->def->operands[1], &k, NULL) && k == 1u) {
                flip = !flip;
                cur = cur->def->operands[0];
                continue;
            }
            if (get_int_const(cur->def->operands[0], &k, NULL) && k == 1u) {
                flip = !flip;
                cur = cur->def->operands[1];
                continue;
            }
        }
        break;
    }
    *base_out = cur;
    *flip_out = flip;
    return true;
}

static int eval_cond_against_fact(const IrValue *cond, const IrValue *fact_cond, bool fact_true) {
    uint64_t kc = 0;
    if (get_int_const(cond, &kc, NULL)) return (int)(kc & 1u);

    const IrValue *cbase = NULL, *fbase = NULL;
    bool cflip = false, fflip = false;
    (void)unwrap_i1_neg(cond, &cbase, &cflip);
    (void)unwrap_i1_neg(fact_cond, &fbase, &fflip);
    bool eff_fact = fflip ? !fact_true : fact_true;

    if (cbase == fbase) {
        return (int)(cflip ? !eff_fact : eff_fact);
    }

    /* Check cmp-vs-cmp correlation on the same LHS value and constant RHS. */
    if (cbase && cbase->def && cbase->def->op == IR_BUILTIN_OP && cbase->def->operand_count == 2 &&
        fbase && fbase->def && fbase->def->op == IR_BUILTIN_OP && fbase->def->operand_count == 2) {
        StrView cp = {0}, fp = {0};
        uint32_t cb = 0, fb = 0;
        if (parse_cmp_pred(cbase->def->at.text, &cp, &cb) &&
            parse_cmp_pred(fbase->def->at.text, &fp, &fb) && cb == fb) {
            uint64_t cc = 0, fc = 0;
            if (cbase->def->operands[0] == fbase->def->operands[0] &&
                get_int_const(cbase->def->operands[1], &cc, NULL) &&
                get_int_const(fbase->def->operands[1], &fc, NULL)) {
                bool implied = false;
                if (cmp_implies(fp, fc, eff_fact, cp, cc, cb, &implied)) {
                    return (int)(cflip ? !implied : implied);
                }
            }
        }
    }
    return -1;
}

/* Evaluates a predicate condition on edge (pred -> dest) by walking up a
 * bounded chain of unique-predecessor branch edges. */
static int known_cond_on_edge(const IrBlock *pred, const IrBlock *dest,
                              const IrValue *cond, const IrDom *dom) {
    (void)dom;
    uint64_t kc = 0;
    if (get_int_const(cond, &kc, NULL)) return (int)(kc & 1u);

    const IrBlock *cur = dest;
    const IrBlock *prev = pred;
    for (uint32_t depth = 0; depth < 8u && prev; depth++) {
        const IrInst *pt = prev->last;
        if (pt && pt->op == IR_COND_BR_OP && pt->at.succ_count == 2) {
            bool is_yes = (pt->at.succs[0].block == cur);
            bool is_no = (pt->at.succs[1].block == cur);
            if (is_yes != is_no) {
                int r = eval_cond_against_fact(cond, pt->operands[0], is_yes);
                if (r >= 0) return r;
            }
        }
        if (prev->preds.count != 1) break;
        cur = prev;
        prev = prev->preds.items[0];
        if (prev == pred) break;
    }
    return -1;
}

static bool block_is_threadable_pure(const IrBlock *b) {
    uint32_t cnt = 0;
    for (const IrInst *i = b->first; i && i != b->last; i = i->next) {
        if (++cnt > CFG_MAX_THREAD_INSTS) return false;
        if (!is_pure_no_trap_inst(i)) return false;
    }
    return true;
}

static bool block_defs_only_used_inside(const IrBlock *b, bool ignore_single_param_use) {
    (void)ignore_single_param_use;
    /* Require no value defined inside b (params or inst results) is used outside b.
     * In rapidc, checking via a quick walk over all blocks guarantees exact soundness
     * even without storing def-use lists. */
    const IrFunc *f = b->func;
    for (uint32_t ob = 0; ob < f->blocks.count; ob++) {
        const IrBlock *other = f->blocks.items[ob];
        if (other == b) continue;
        for (const IrInst *i = other->first; i; i = i->next) {
            for (uint32_t n = 0; n < i->operand_count; n++) {
                const IrValue *op = i->operands[n];
                const IrBlock *db = op->def ? op->def->block : op->block;
                if (db == b) return false;
            }
        }
    }
    return true;
}

typedef struct EnumFact {
    const IrValue *enum_val;
    const Dcl *case_decl;
    IrValue *payload; /* NULL if no payload param */
    uint32_t epoch;   /* 0 for pure value facts; mem epoch for addr facts */
    bool is_addr;
} EnumFact;

typedef struct ExtractFact {
    IrOp op;
    const IrValue *base;
    const Dcl *decl;
    uint32_t index;
    IrValue *result;
    uint32_t epoch;   /* 0 for pure value facts; mem epoch for addr facts */
} ExtractFact;

typedef struct LoadFact {
    const IrValue *loaded;
    const IrValue *addr;
    uint32_t epoch;
} LoadFact;

typedef struct EpochUndo {
    uint32_t idx;
    uint32_t old_epoch;
} EpochUndo;

typedef struct DomCorrFrame {
    IrBlock *bb;
    IrBlock *idom_bb;
    uint32_t next_child;
    uint32_t enum_mark;
    uint32_t ext_mark;
    uint32_t load_mark;
    uint32_t enum_undo_mark;
    uint32_t load_undo_mark;
    uint32_t epoch;
} DomCorrFrame;

typedef struct DomCorrChildren {
    uint32_t *head;
    uint32_t *next;
    IrBlock **by_id;
} DomCorrChildren;

static DomCorrChildren build_dom_corr_children(const IrFunc *f, const IrDom *dom, Arena *arena) {
    uint32_t bc = f->block_count ? f->block_count : 1;
    DomCorrChildren dt = {
        .head = ONE_NEW_N(arena, uint32_t, bc),
        .next = ONE_NEW_N(arena, uint32_t, bc),
        .by_id = ONE_NEW_N(arena, IrBlock *, bc),
    };
    IrBlock **at = ONE_NEW_N(arena, IrBlock *, bc + 1u);
    for (uint32_t b = 0; b < f->blocks.count; b++) {
        IrBlock *bb = f->blocks.items[b];
        if (bb->id < bc) dt.by_id[bb->id] = bb;
        if (bb->id < dom->block_count && dom->size[bb->id]) {
            at[dom->first[bb->id]] = bb;
        }
    }
    uint32_t *stack = ONE_NEW_N(arena, uint32_t, bc + 1u);
    uint32_t depth = 0;
    for (uint32_t k = 0; k < bc && at[k]; k++) {
        IrBlock *bb = at[k];
        while (depth > 0) {
            uint32_t pid = stack[depth - 1u];
            if (k < dom->first[pid] + dom->size[pid]) break;
            depth--;
        }
        if (depth > 0) {
            uint32_t pid = stack[depth - 1u];
            dt.next[bb->id] = dt.head[pid];
            dt.head[pid] = bb->id + 1u;
        }
        stack[depth++] = bb->id;
    }
    return dt;
}

static bool addr_enum_same(const IrValue *a, const IrValue *b) {
    if (a == b) return true;
    if (!a || !b || !a->is_addr || !b->is_addr || a->ty != b->ty) return false;
    for (int depth = 0; depth < 12 && a && b; depth++) {
        while (a && a->def && a->def->op == IR_BEGIN_ACCESS_OP &&
               !(a->def->at.flags & IR_F_DYNAMIC) && a->def->operand_count == 1)
            a = a->def->operands[0];
        while (b && b->def && b->def->op == IR_BEGIN_ACCESS_OP &&
               !(b->def->at.flags & IR_F_DYNAMIC) && b->def->operand_count == 1)
            b = b->def->operands[0];
        if (a == b) return true;
        if (!a || !b || !a->def || !b->def || a->def->op != b->def->op) return false;
        if (a->def->operand_count != 1 || b->def->operand_count != 1) return false;
        if (a->def->op == IR_STRUCT_ELEMENT_ADDR_OP || a->def->op == IR_ENUM_DATA_ADDR_OP) {
            if (a->def->at.decl != b->def->at.decl) return false;
        } else if (a->def->op == IR_TUPLE_ELEMENT_ADDR_OP) {
            if (a->def->at.index != b->def->at.index) return false;
        } else {
            return false;
        }
        a = a->def->operands[0];
        b = b->def->operands[0];
    }
    return a == b;
}

static bool find_enum_fact(const EnumFact *facts, uint32_t count, const IrValue *ev,
                           uint32_t cur_epoch, const Dcl **decl_out, IrValue **payload_out) {
    bool want_addr = ev && ev->is_addr;
    for (uint32_t k = count; k-- > 0;) {
        if (facts[k].is_addr != want_addr) continue;
        if (want_addr) {
            if (facts[k].epoch != cur_epoch) continue;
            if (!addr_enum_same(facts[k].enum_val, ev)) continue;
        } else if (facts[k].enum_val != ev) {
            continue;
        }
        *decl_out = facts[k].case_decl;
        *payload_out = facts[k].payload;
        return true;
    }
    if (ev && !ev->is_addr && ev->own == IR_NONE && ev->def &&
        ev->def->op == IR_ENUM_OP && ev->def->at.decl) {
        *decl_out = ev->def->at.decl;
        *payload_out = (ev->def->operand_count == 1 && !ev->def->operands[0]->is_addr &&
                        ev->def->operands[0]->own == IR_NONE)
                           ? ev->def->operands[0]
                           : NULL;
        return true;
    }
    return false;
}

static bool dom_corr_may_clobber(const IrInst *i) {
    if (!i) return false;
    if (ir_may_call(i) || ir_may_suspend(i) || ir_may_yield(i)) return true;
    if (i->op == IR_LOAD_OP && (i->at.flags & IR_F_TAKE)) return true;
    switch (i->op) {
    case IR_STORE_OP:
    case IR_STORE_BORROW_OP:
    case IR_STORE_REF_OP:
    case IR_COPY_ADDR_OP:
    case IR_DESTROY_ADDR_OP:
    case IR_DEALLOC_STACK_OP:
    case IR_INJECT_ENUM_ADDR_OP:
    case IR_INIT_ENUM_DATA_ADDR_OP:
    case IR_TAKE_ENUM_DATA_ADDR_OP:
    case IR_INIT_EXISTENTIAL_ADDR_OP:
    case IR_DEINIT_EXISTENTIAL_ADDR_OP:
    case IR_ASSIGN_OP:
    case IR_ASSIGN_OR_INIT_OP:
        return true;
    case IR_BUILTIN_OP:
        return (ir_effects_builtin(i) &
                (IR_EFF_WRITE_MEM | IR_EFF_BARRIER | IR_EFF_RELEASE |
                 IR_EFF_MAY_CALL | IR_EFF_UNKNOWN)) != 0;
    default:
        return false;
    }
}

static bool dom_corr_clobbers_addr(const IrFunc *f, const bool *non_esc,
                                   const IrInst *i, const IrValue *ev) {
    if (!i) return false;
    if (ir_may_call(i) || ir_may_suspend(i) || ir_may_yield(i)) return true;
    if (!ev || !ev->is_addr || !non_esc) return dom_corr_may_clobber(i);
    const IrValue *base_ev = ev;
    for (int d = 0; d < 12 && base_ev && base_ev->def &&
                    base_ev->def->op == IR_ENUM_DATA_ADDR_OP &&
                    base_ev->def->operand_count == 1; d++) {
        base_ev = base_ev->def->operands[0];
    }
    const IrValue *dst = NULL;
    if (i->op == IR_LOAD_OP && (i->at.flags & IR_F_TAKE) && i->operand_count >= 1) {
        dst = i->operands[0];
    } else if ((i->op == IR_STORE_OP || i->op == IR_STORE_BORROW_OP ||
                i->op == IR_STORE_REF_OP || i->op == IR_ASSIGN_OP ||
                i->op == IR_ASSIGN_OR_INIT_OP) && i->operand_count >= 2) {
        dst = i->operands[1];
    } else if (i->op == IR_COPY_ADDR_OP && !(i->at.flags & IR_F_TAKE) && i->operand_count >= 2) {
        dst = i->operands[1];
    } else if (i->op == IR_DEALLOC_STACK_OP && i->operand_count >= 1) {
        dst = i->operands[0];
    } else if (i->op == IR_DESTROY_ADDR_OP && i->operand_count >= 1 &&
               f && f->module && f->module->cx && i->operands[0] && i->operands[0]->ty) {
        const TlInfo *info = tl_info(f->module->cx, i->operands[0]->ty, f->generics);
        if (info && info->is.known && info->is.trivial) dst = i->operands[0];
    }
    if (dst && dst->is_addr) {
        AddrKey kd, ke;
        addr_classify(f, non_esc, dst, &kd);
        addr_classify(f, non_esc, base_ev, &ke);
        /* Stripping enum_data_addr widens ke to its container, so NO-alias stays sound. */
        if (addr_alias(&kd, &ke) == ALIAS_NO) return false;
        return true;
    }
    return dom_corr_may_clobber(i);
}

static bool dom_corr_block_clobbers_addr(const IrFunc *f, const bool *non_esc,
                                         const IrBlock *bb, const IrValue *ev) {
    for (const IrInst *i = bb->first; i; i = i->next) {
        if (dom_corr_clobbers_addr(f, non_esc, i, ev)) return true;
    }
    return false;
}

static bool dom_corr_block_clobbers(const IrBlock *bb) {
    for (const IrInst *i = bb->first; i; i = i->next) {
        if (dom_corr_may_clobber(i)) return true;
    }
    return false;
}

static IrValue *find_extract_fact(const ExtractFact *facts, uint32_t count, const IrInst *i) {
    if (i->op != IR_STRUCT_EXTRACT_OP && i->op != IR_TUPLE_EXTRACT_OP) return NULL;
    if (i->operand_count != 1 || i->result_count != 1) return NULL;
    const IrValue *base = i->operands[0];
    if (!base || base->is_addr || base->own != IR_NONE) return NULL;
    if (i->results[0]->is_addr || i->results[0]->own != IR_NONE) return NULL;
    for (uint32_t k = count; k-- > 0;) {
        if (facts[k].op != i->op || facts[k].base != base) continue;
        if (i->op == IR_STRUCT_EXTRACT_OP && facts[k].decl == i->at.decl &&
            facts[k].result->ty == i->results[0]->ty) {
            return facts[k].result;
        }
        if (i->op == IR_TUPLE_EXTRACT_OP && facts[k].index == i->at.index &&
            facts[k].result->ty == i->results[0]->ty) {
            return facts[k].result;
        }
    }
    return NULL;
}

static bool dom_path_is_clobber_free(const IrBlock *idom, const IrBlock *bb,
                                     const IrDom *dom, const bool *blk_clobber,
                                     uint32_t bc, Arena *arena) {
    if (!idom || !bb || idom == bb || bb->id >= bc || !bb->preds.count) return false;
    bool *seen = ONE_NEW_N(arena, bool, bc);
    IrBlock **work = ONE_NEW_N(arena, IrBlock *, bc);
    uint32_t sp = 0;
    for (uint32_t p = 0; p < bb->preds.count; p++) {
        IrBlock *pb = bb->preds.items[p];
        if (!pb || pb == bb || pb->id >= bc) return false;
        if (pb == idom) continue;
        if (!ir_dominates(dom, idom, pb) || ir_dominates(dom, bb, pb) || blk_clobber[pb->id])
            return false;
        if (!seen[pb->id]) {
            seen[pb->id] = true;
            work[sp++] = pb;
        }
    }
    while (sp > 0) {
        IrBlock *cur = work[--sp];
        if (!cur->preds.count) return false;
        for (uint32_t p = 0; p < cur->preds.count; p++) {
            IrBlock *pb = cur->preds.items[p];
            if (!pb || pb == bb || pb->id >= bc) return false;
            if (pb == idom) continue;
            if (!ir_dominates(dom, idom, pb) || ir_dominates(dom, bb, pb) || blk_clobber[pb->id])
                return false;
            if (!seen[pb->id]) {
                seen[pb->id] = true;
                work[sp++] = pb;
            }
        }
    }
    return true;
}

/* A direct injection into a fresh enum slot fixes the tag for the
 * lifetime of that allocation if the address never escapes or changes.
 * Check every use, including backedges and calls on alternate paths. */
static const Dcl **private_enum_tags(IrFunc *f, Arena *arena) {
    const Dcl **tags = ONE_NEW_N(arena, const Dcl *, f->value_count);
    for (uint32_t b = 0; b < f->blocks.count; ++b) {
        for (IrInst *i = f->blocks.items[b]->first; i; i = i->next) {
            if (i->op == IR_INJECT_ENUM_ADDR_OP && i->at.decl && i->prev &&
                i->prev->op == IR_ALLOC_STACK_OP && i->operands[0]->def == i->prev)
                tags[i->operands[0]->id] = i->at.decl;
        }
    }
    for (uint32_t b = 0; b < f->blocks.count; ++b) {
        for (IrInst *i = f->blocks.items[b]->first; i; i = i->next) {
            for (uint32_t k = 0; k < i->operand_count; ++k) {
                IrValue *v = i->operands[k];
                if (!tags[v->id] || v->def->next == i) continue;
                if (i->op == IR_DESTROY_ADDR_OP || i->op == IR_DEALLOC_STACK_OP ||
                    i->op == IR_DEBUG_VALUE_OP || i->op == IR_FIX_LIFETIME_OP ||
                    (i->op == IR_SWITCH_ENUM_ADDR_OP && !k) ||
                    (i->op == IR_COPY_ADDR_OP && !k && !(i->at.flags & IR_F_TAKE))) continue;
                if (i->op == IR_APPLY_OP && k) {
                    const IrSig *sig = ir_call_sig(f->module->cx, i, f->generics);
                    if (sig && !sig->async && sig->coro == IR_CORO_NONE) {
                        uint32_t p = k - 1 - ir_sig_first_param(sig);
                        if (p < sig->param_count && sig->params[p].conv == IR_INDIRECT_IN_GUARANTEED)
                            continue;
                    }
                }
                tags[v->id] = NULL;
            }
        }
    }
    return tags;
}

/* A local copy immediately followed by a switch has the source tag.
 * Preserve the copy and all of its lifetime operations. */
static const Dcl *copied_enum_tag(IrInst *term, const Dcl *const *tags) {
    IrValue *v = term->operands[0];
    IrInst *copy = term->prev;
    if (copy && copy->op == IR_COPY_ADDR_OP && copy->at.flags == IR_F_INIT &&
        copy->operands[1] == v && v->def && v->def->op == IR_ALLOC_STACK_OP &&
        copy->prev == v->def && copy->operands[0]->ty == v->ty)
        v = copy->operands[0];
    const Dcl *tag = tags[v->id];
    if (tag) for (uint32_t k = 0; k < term->at.case_count; ++k)
        if (!term->at.cases[k].is_default && term->at.cases[k].decl == tag) return tag;
    return NULL;
}

/* Dominator-tree propagation of trivial enum cases, unchecked_enum_data
 * payloads, and pure struct/tuple extracts. */
static bool dom_correlate_enums_and_extracts(IrFunc *f, Arena *arena,
                                             IrDom **dom_out, bool **non_esc_out) {
    if (dom_out) *dom_out = NULL;
    if (non_esc_out) *non_esc_out = NULL;
    if (!f->blocks.count) return false;
    bool has_work = false;
    for (uint32_t b = 0; b < f->blocks.count && !has_work; b++) {
        for (const IrInst *i = f->blocks.items[b]->first; i; i = i->next) {
            if (i->op == IR_SWITCH_ENUM_OP || i->op == IR_SWITCH_ENUM_ADDR_OP ||
                i->op == IR_STRUCT_EXTRACT_OP || i->op == IR_TUPLE_EXTRACT_OP ||
                i->op == IR_UNCHECKED_ENUM_DATA_OP || i->op == IR_LOAD_OP ||
                i->op == IR_LOAD_BORROW_OP) {
                has_work = true;
                break;
            }
        }
    }
    if (!has_work) return false;
    ir_preds(f);
    IrDom *dom = ir_dom(f, arena);
    DomCorrChildren dt = build_dom_corr_children(f, dom, arena);
    const Dcl **private_tags = NULL;
    ONE_VEC(EnumFact) efacts = {0};
    ONE_VEC(ExtractFact) xfacts = {0};
    ONE_VEC(LoadFact) lfacts = {0};
    ONE_VEC(EpochUndo) eundo = {0};
    ONE_VEC(EpochUndo) lundo = {0};
    ReplList rl = {0};
    InstVec dead = {0};
    bool term_changed = false;
    bool *non_esc = compute_non_escaping_stacks(f, arena);

    uint32_t bc = f->block_count ? f->block_count : 1;
    bool *blk_clobber = ONE_NEW_N(arena, bool, bc);
    for (uint32_t b = 0; b < f->blocks.count; b++) {
        IrBlock *xb = f->blocks.items[b];
        if (xb && xb->id < bc) blk_clobber[xb->id] = dom_corr_block_clobbers(xb);
    }
    bool *entered = ONE_NEW_N(arena, bool, bc);
    DomCorrFrame *stack = ONE_NEW_N(arena, DomCorrFrame, bc + 1u);
    uint32_t sp = 0;
    uint32_t next_epoch = 2u;
    stack[sp++] = (DomCorrFrame){
        .bb = f->blocks.items[0],
        .idom_bb = NULL,
        .next_child = dt.head[f->blocks.items[0]->id],
        .enum_mark = 0,
        .ext_mark = 0,
        .load_mark = 0,
        .enum_undo_mark = 0,
        .load_undo_mark = 0,
        .epoch = 1u,
    };

    while (sp) {
        DomCorrFrame *fr = &stack[sp - 1u];
        IrBlock *bb = fr->bb;
        if (!entered[bb->id]) {
            entered[bb->id] = true;
            fr->enum_mark = efacts.count;
            fr->ext_mark = xfacts.count;
            fr->load_mark = lfacts.count;
            fr->enum_undo_mark = eundo.count;
            fr->load_undo_mark = lundo.count;
            uint32_t cur_epoch;
            if (bb->preds.count == 1) {
                cur_epoch = fr->epoch;
            } else if (fr->idom_bb &&
                       dom_path_is_clobber_free(fr->idom_bb, bb, dom, blk_clobber, bc, arena)) {
                cur_epoch = fr->epoch;
            } else {
                cur_epoch = next_epoch++;
            }

            /* Record enum fact if bb has a unique switch_enum or switch_enum_addr pred edge. */
            if (bb->preds.count == 1) {
                IrBlock *pb = bb->preds.items[0];
                IrInst *pt = pb ? pb->last : NULL;
                if (pt && (pt->op == IR_SWITCH_ENUM_OP || pt->op == IR_SWITCH_ENUM_ADDR_OP) &&
                    pt->operand_count == 1 && pt->at.case_count == pt->at.succ_count) {
                    const IrValue *ev = pt->operands[0];
                    bool is_addr = (pt->op == IR_SWITCH_ENUM_ADDR_OP);
                    if (ev && ev->is_addr == is_addr && ev->own == IR_NONE) {
                        uint32_t match_count = 0, match_idx = 0;
                        for (uint32_t s = 0; s < pt->at.succ_count; s++) {
                            if (pt->at.succs[s].block == bb) {
                                match_count++;
                                match_idx = s;
                            }
                        }
                        if (match_count == 1 && !pt->at.cases[match_idx].is_default &&
                            pt->at.cases[match_idx].decl && pt->at.succs[match_idx].count == 0) {
                            IrValue *pl = (!is_addr && bb->params.count == 1 &&
                                           !bb->params.items[0]->is_addr &&
                                           bb->params.items[0]->own == IR_NONE)
                                              ? bb->params.items[0]
                                              : NULL;
                            *ONE_PUSH(arena, &efacts) = (EnumFact){
                                .enum_val = ev,
                                .case_decl = pt->at.cases[match_idx].decl,
                                .payload = pl,
                                .epoch = is_addr ? cur_epoch : 0u,
                                .is_addr = is_addr,
                            };
                            /* Correlate switch_enum on a clobber-free load back to its address. */
                            if (!is_addr) {
                                for (uint32_t lk = lfacts.count; lk-- > 0;) {
                                    if (lfacts.items[lk].loaded == ev &&
                                        lfacts.items[lk].epoch == cur_epoch) {
                                        *ONE_PUSH(arena, &efacts) = (EnumFact){
                                            .enum_val = lfacts.items[lk].addr,
                                            .case_decl = pt->at.cases[match_idx].decl,
                                            .payload = NULL,
                                            .epoch = cur_epoch,
                                            .is_addr = true,
                                        };
                                        break;
                                    }
                                }
                            }
                        }
                    }
                }
            }

            /* Walk instructions in bb: fold extracts, unchecked_enum_data, correlate loads, and track epoch. */
            for (IrInst *i = bb->first; i; i = i->next) {
                if (((i->op == IR_LOAD_OP && !(i->at.flags & IR_F_TAKE)) ||
                     i->op == IR_LOAD_BORROW_OP) &&
                    i->operand_count == 1 && i->result_count == 1 &&
                    i->operands[0] && i->operands[0]->is_addr && i->operands[0]->own == IR_NONE &&
                    !i->results[0]->is_addr && i->results[0]->own == IR_NONE) {
                    *ONE_PUSH(arena, &lfacts) = (LoadFact){
                        .loaded = i->results[0],
                        .addr = i->operands[0],
                        .epoch = cur_epoch,
                    };
                    const Dcl *kdecl = NULL;
                    IrValue *kpl = NULL;
                    if (find_enum_fact(efacts.items, efacts.count, i->operands[0], cur_epoch, &kdecl, &kpl) &&
                        kdecl) {
                        *ONE_PUSH(arena, &efacts) = (EnumFact){
                            .enum_val = i->results[0],
                            .case_decl = kdecl,
                            .payload = NULL,
                            .epoch = 0u,
                            .is_addr = false,
                        };
                    }
                    continue;
                }
                if (i->op == IR_STRUCT_EXTRACT_OP || i->op == IR_TUPLE_EXTRACT_OP) {
                    IrValue *prev = find_extract_fact(xfacts.items, xfacts.count, i);
                    if (prev) {
                        repl_add(arena, &rl, i->results[0], prev);
                        *ONE_PUSH(arena, &dead) = i;
                    } else if (i->operand_count == 1 && i->result_count == 1 &&
                               !i->operands[0]->is_addr && i->operands[0]->own == IR_NONE &&
                               !i->results[0]->is_addr && i->results[0]->own == IR_NONE) {
                        *ONE_PUSH(arena, &xfacts) = (ExtractFact){
                            .op = i->op,
                            .base = i->operands[0],
                            .decl = i->op == IR_STRUCT_EXTRACT_OP ? i->at.decl : NULL,
                            .index = i->op == IR_TUPLE_EXTRACT_OP ? i->at.index : 0,
                            .result = i->results[0],
                        };
                    }
                    continue;
                }
                if (i->op == IR_UNCHECKED_ENUM_DATA_OP && i->operand_count == 1 &&
                    i->result_count == 1 && i->at.decl && !i->results[0]->is_addr &&
                    i->results[0]->own == IR_NONE) {
                    const Dcl *kdecl = NULL;
                    IrValue *kpl = NULL;
                    if (find_enum_fact(efacts.items, efacts.count, i->operands[0], cur_epoch, &kdecl, &kpl) &&
                        kdecl == i->at.decl && kpl && kpl->ty == i->results[0]->ty &&
                        !kpl->is_addr && kpl->own == IR_NONE) {
                        repl_add(arena, &rl, i->results[0], kpl);
                        *ONE_PUSH(arena, &dead) = i;
                    }
                    continue;
                }
                if ((i->op == IR_SELECT_ENUM_OP || i->op == IR_SELECT_ENUM_ADDR_OP) &&
                    i->operand_count >= 2 && i->result_count == 1 && i->at.cases &&
                    !i->results[0]->is_addr && i->results[0]->own == IR_NONE) {
                    const Dcl *kdecl = NULL;
                    IrValue *kpl = NULL;
                    if (find_enum_fact(efacts.items, efacts.count, i->operands[0], cur_epoch, &kdecl, &kpl) && kdecl) {
                        IrValue *picked = NULL, *def_v = NULL;
                        for (uint32_t c = 0; c < i->at.case_count && c + 1u < i->operand_count; c++) {
                            if (i->at.cases[c].is_default) def_v = i->operands[c + 1u];
                            else if (i->at.cases[c].decl == kdecl) { picked = i->operands[c + 1u]; break; }
                        }
                        if (!picked) picked = def_v;
                        if (picked && picked->ty == i->results[0]->ty &&
                            !picked->is_addr && picked->own == IR_NONE) {
                            repl_add(arena, &rl, i->results[0], picked);
                            *ONE_PUSH(arena, &dead) = i;
                        }
                    }
                    continue;
                }
                if (dom_corr_may_clobber(i)) {
                    if (ir_may_call(i) || ir_may_suspend(i) || ir_may_yield(i)) {
                        cur_epoch = next_epoch++;
                    } else {
                        for (uint32_t fk = 0; fk < efacts.count; fk++) {
                            if (efacts.items[fk].is_addr && efacts.items[fk].epoch == cur_epoch &&
                                dom_corr_clobbers_addr(f, non_esc, i, efacts.items[fk].enum_val)) {
                                *ONE_PUSH(arena, &eundo) = (EpochUndo){fk, efacts.items[fk].epoch};
                                efacts.items[fk].epoch = UINT32_MAX;
                            }
                        }
                        for (uint32_t lk = 0; lk < lfacts.count; lk++) {
                            if (lfacts.items[lk].epoch == cur_epoch &&
                                dom_corr_clobbers_addr(f, non_esc, i, lfacts.items[lk].addr)) {
                                *ONE_PUSH(arena, &lundo) = (EpochUndo){lk, lfacts.items[lk].epoch};
                                lfacts.items[lk].epoch = UINT32_MAX;
                            }
                        }
                    }
                }
            }
            fr->epoch = cur_epoch;

            IrInst *term = bb->last;
            if (term && (term->op == IR_SWITCH_ENUM_OP || term->op == IR_SWITCH_ENUM_ADDR_OP) &&
                term->operand_count == 1 && term->at.case_count == term->at.succ_count &&
                term->at.succ_count >= 1) {
                IrValue *ev = term->operands[0];
                bool is_addr = (term->op == IR_SWITCH_ENUM_ADDR_OP);
                const Dcl *kdecl = NULL;
                IrValue *kpl = NULL;
                if (ev && ev->is_addr == is_addr && ev->own == IR_NONE) {
                    if (!find_enum_fact(efacts.items, efacts.count, ev, cur_epoch, &kdecl, &kpl) &&
                        is_addr && ev->def && ev->def->op == IR_ALLOC_STACK_OP) {
                        if (!private_tags) private_tags = private_enum_tags(f, arena);
                        kdecl = copied_enum_tag(term, private_tags);
                    }
                }
                if (kdecl) {
                    int pick = -1, def = -1;
                    for (uint32_t c = 0; c < term->at.case_count; c++) {
                        if (term->at.cases[c].is_default) def = (int)c;
                        else if (term->at.cases[c].decl == kdecl) {
                            pick = (int)c;
                            break;
                        }
                    }
                    bool is_def = false;
                    if (pick < 0) {
                        pick = def;
                        is_def = true;
                    }
                    if (pick >= 0) {
                        const IrSucc *s = &term->at.succs[pick];
                        IrBlock *dst = s->block;
                        if (dst && dst->params.count == s->count) {
                            replace_term_with_br(f, term, dst, term->operands + s->first, s->count);
                            term_changed = true;
                        } else if (!is_addr && dst && dst->params.count == s->count + 1u) {
                            IrValue *lead = is_def ? ev : kpl;
                            if (lead && lead->ty == dst->params.items[0]->ty &&
                                !lead->is_addr && lead->own == IR_NONE) {
                                IrValue **args = ONE_NEW_N(arena, IrValue *, s->count + 1u);
                                args[0] = lead;
                                for (uint32_t k = 0; k < s->count; k++)
                                    args[k + 1u] = term->operands[s->first + k];
                                replace_term_with_br(f, term, dst, args, s->count + 1u);
                                term_changed = true;
                            }
                        }
                    }
                }
            }
        }

        if (fr->next_child) {
            IrBlock *child = dt.by_id[fr->next_child - 1u];
            fr->next_child = dt.next[fr->next_child - 1u];
            if (child && child->id < dom->block_count && dom->size[child->id]) {
                stack[sp++] = (DomCorrFrame){
                    .bb = child,
                    .idom_bb = bb,
                    .next_child = dt.head[child->id],
                    .enum_mark = efacts.count,
                    .ext_mark = xfacts.count,
                    .load_mark = lfacts.count,
                    .enum_undo_mark = eundo.count,
                    .load_undo_mark = lundo.count,
                    .epoch = fr->epoch,
                };
            }
        } else {
            while (eundo.count > fr->enum_undo_mark) {
                EpochUndo u = eundo.items[--eundo.count];
                if (u.idx < efacts.count) efacts.items[u.idx].epoch = u.old_epoch;
            }
            while (lundo.count > fr->load_undo_mark) {
                EpochUndo u = lundo.items[--lundo.count];
                if (u.idx < lfacts.count) lfacts.items[u.idx].epoch = u.old_epoch;
            }
            efacts.count = fr->enum_mark;
            xfacts.count = fr->ext_mark;
            lfacts.count = fr->load_mark;
            sp--;
        }
    }

    bool changed = term_changed;
    if (rl.old_v.count) changed |= repl_apply(f, arena, &rl);
    for (uint32_t k = 0; k < dead.count; k++) {
        IrInst *di = dead.items[k];
        if (!di->block) continue;
        if (di->result_count && di->results[0]->uses != 0) continue;
        ir_remove(di);
        changed = true;
    }
    if (term_changed) {
        ir_preds(f);
        ir_opt_cfg_remove_unreachable(f, arena);
    } else {
        if (dom_out) *dom_out = dom;
        if (non_esc_out) *non_esc_out = non_esc;
    }
    return changed;
}

static bool known_enum_on_edge(const IrFunc *f, const bool *non_esc,
                               const IrBlock *pred, const IrBlock *dest,
                               const IrValue *ev, const Dcl **decl_out,
                               IrValue **payload_out) {
    if (!ev || ev->own != IR_NONE) return false;
    bool want_addr = ev->is_addr;
    const IrBlock *cur = dest;
    const IrBlock *prev = pred;
    for (uint32_t depth = 0; depth < 8u && prev; depth++) {
        const IrInst *pt = prev->last;
        if (pt && pt->operand_count == 1 && pt->at.case_count == pt->at.succ_count) {
            bool match = false;
            if (!want_addr && pt->op == IR_SWITCH_ENUM_OP && pt->operands[0] == ev) {
                match = true;
            } else if (want_addr && pt->op == IR_SWITCH_ENUM_ADDR_OP &&
                       addr_enum_same(pt->operands[0], ev)) {
                match = true;
            } else if (want_addr && pt->op == IR_SWITCH_ENUM_OP && pt->operands[0] &&
                       !pt->operands[0]->is_addr && pt->operands[0]->def &&
                       ((pt->operands[0]->def->op == IR_LOAD_OP &&
                         !(pt->operands[0]->def->at.flags & IR_F_TAKE)) ||
                        pt->operands[0]->def->op == IR_LOAD_BORROW_OP) &&
                       pt->operands[0]->def->block == prev &&
                       pt->operands[0]->def->operand_count == 1 &&
                       addr_enum_same(pt->operands[0]->def->operands[0], ev)) {
                bool clob = false;
                for (const IrInst *ci = pt->operands[0]->def->next; ci && ci != pt; ci = ci->next) {
                    if (dom_corr_clobbers_addr(f, non_esc, ci, ev)) { clob = true; break; }
                }
                if (!clob) match = true;
            }
            if (match) {
                uint32_t match_count = 0, match_idx = 0;
                for (uint32_t s = 0; s < pt->at.succ_count; s++) {
                    if (pt->at.succs[s].block == cur) {
                        match_count++;
                        match_idx = s;
                    }
                }
                if (match_count == 1 && !pt->at.cases[match_idx].is_default &&
                    pt->at.cases[match_idx].decl && pt->at.succs[match_idx].count == 0) {
                    *decl_out = pt->at.cases[match_idx].decl;
                    *payload_out = (!want_addr && pt->op == IR_SWITCH_ENUM_OP &&
                                    cur->params.count == 1 &&
                                    !cur->params.items[0]->is_addr &&
                                    cur->params.items[0]->own == IR_NONE)
                                       ? cur->params.items[0]
                                       : NULL;
                    return true;
                }
            }
        }
        if (want_addr && dom_corr_block_clobbers_addr(f, non_esc, prev, ev)) break;
        if (prev->preds.count != 1) break;
        cur = prev;
        prev = prev->preds.items[0];
        if (prev == pred) break;
    }
    return false;
}

static bool block_is_load_or_addr_proj_switch(const IrFunc *f,
                                              const IrBlock *jb, const IrValue **load_addr_out) {
    if (load_addr_out) *load_addr_out = NULL;
    const IrInst *jt = jb->last;
    if (!jt || jt->operand_count != 1) return false;
    const IrValue *ev = jt->operands[0];
    uint32_t cnt = 0;
    const IrInst *load_inst = NULL;
    for (const IrInst *i = jb->first; i && i != jt; i = i->next) {
        if (++cnt > CFG_MAX_THREAD_INSTS) return false;
        if (i->op == IR_ENUM_DATA_ADDR_OP || i->op == IR_STRUCT_ELEMENT_ADDR_OP ||
            i->op == IR_TUPLE_ELEMENT_ADDR_OP) {
            continue;
        }
        /* A bypass may skip only pure operations. Even a nonescaping stack
         * allocation must be popped on every path through the join. */
        if (i->op == IR_DESTROY_ADDR_OP && i->operand_count == 1 &&
            i->operands[0] && i->operands[0]->ty &&
            f && f->module && f->module->cx) {
            const TlInfo *info = tl_info(f->module->cx, i->operands[0]->ty, f->generics);
            if (info && info->is.known && info->fixed && info->is.trivial)
                continue;
        }
        if (((i->op == IR_LOAD_OP && !(i->at.flags & IR_F_TAKE)) || i->op == IR_LOAD_BORROW_OP) &&
            i->operand_count == 1 && i->result_count == 1 &&
            i->operands[0] && i->operands[0]->is_addr && i->operands[0]->own == IR_NONE &&
            i->results[0] && !i->results[0]->is_addr && i->results[0]->own == IR_NONE) {
            if (!load_inst && jt->op == IR_SWITCH_ENUM_OP && i->results[0] == ev) {
                load_inst = i;
                continue;
            }
            /* Allow an unrelated trivial load whose result stays dead/local. */
            if (i->op == IR_LOAD_OP && i->results[0]->uses == 0 && i->operands[0]->ty &&
                f && f->module && f->module->cx) {
                const TlInfo *info = tl_info(f->module->cx, i->operands[0]->ty, f->generics);
                if (info && info->is.known && info->fixed && info->is.trivial)
                    continue;
            }
        }
        return false;
    }
    if (load_addr_out && load_inst) *load_addr_out = load_inst->operands[0];
    return true;
}

static bool is_small_trivial_enum_payload(const IrFunc *f, const Dcl *cdecl, const Ty *enum_ty) {
    if (!f || !f->module || !f->module->cx || !cdecl || !enum_ty) return false;
    const TlEnum *en = tl_enum(f->module->cx, enum_ty, f->generics);
    if (!en) return false;
    for (uint32_t k = 0; k < en->case_count; k++) {
        if (en->cases[k].decl != cdecl) continue;
        const Ty *pt = en->cases[k].payload;
        if (!pt) return true;
        const TlInfo *info = tl_info(f->module->cx, pt, f->generics);
        return info && info->is.known && info->fixed && info->is.trivial &&
               !info->is.address_only && info->size <= 16u;
    }
    return false;
}

static bool succ_safe_to_bypass_jb(const IrFunc *f, const IrBlock *jb,
                                     const IrSucc *s, const IrInst *jt, Arena *arena) {
    if (!s || !s->block || s->block == jb) return false;
    for (uint32_t k = 0; k < s->count; k++) {
        const IrValue *ev = jt->operands[s->first + k];
        const IrBlock *db = ev->def ? ev->def->block : ev->block;
        if (db == jb || ev->own != IR_NONE) return false;
    }
    uint32_t nblk = f->block_count;
    if (nblk == 0 || s->block->id >= nblk) return false;
    bool *visited = ONE_NEW_N(arena, bool, nblk);
    IrBlock **work = ONE_NEW_N(arena, IrBlock *, nblk);
    uint32_t sp = 0;
    visited[s->block->id] = true;
    work[sp++] = s->block;
    while (sp > 0) {
        IrBlock *vb = work[--sp];
        if (vb == jb) continue;
        for (const IrInst *ins = vb->first; ins; ins = ins->next) {
            for (uint32_t k = 0; k < ins->operand_count; k++) {
                const IrValue *op = ins->operands[k];
                if (!op) continue;
                const IrBlock *db = op->def ? op->def->block : op->block;
                if (db == jb) return false;
            }
        }
        const IrInst *last = vb->last;
        if (!last) continue;
        for (uint32_t k = 0; k < last->at.succ_count; k++) {
            IrBlock *nx = last->at.succs[k].block;
            if (!nx || nx == jb || nx->id >= nblk || visited[nx->id]) continue;
            visited[nx->id] = true;
            work[sp++] = nx;
        }
    }
    return true;
}

static IrBlock **build_idom_array(const IrFunc *f, const IrDom *dom, Arena *arena) {
    uint32_t bc = f->block_count ? f->block_count : 1;
    IrBlock **idom = ONE_NEW_N(arena, IrBlock *, bc);
    IrBlock **at = ONE_NEW_N(arena, IrBlock *, bc + 1u);
    for (uint32_t b = 0; b < f->blocks.count; b++) {
        IrBlock *bb = f->blocks.items[b];
        if (bb->id < dom->block_count && dom->size[bb->id]) at[dom->first[bb->id]] = bb;
    }
    IrBlock **stack = ONE_NEW_N(arena, IrBlock *, bc + 1u);
    uint32_t depth = 0;
    for (uint32_t k = 0; k < bc && at[k]; k++) {
        IrBlock *bb = at[k];
        while (depth > 0) {
            IrBlock *p = stack[depth - 1u];
            if (k < dom->first[p->id] + dom->size[p->id]) break;
            depth--;
        }
        if (depth > 0) idom[bb->id] = stack[depth - 1u];
        stack[depth++] = bb;
    }
    return idom;
}

static int eval_cond_against_doms(const IrFunc *f, const IrBlock *const *idom,
                                  const IrBlock *bb, const IrValue *cond, uint32_t depth) {
    uint64_t kc = 0;
    if (get_int_const(cond, &kc, NULL)) return (int)(kc & 1u);
    if (depth > 4u || !cond) return -1;

    const IrValue *base = NULL;
    bool flip = false;
    (void)unwrap_i1_neg(cond, &base, &flip);

    /* Walk strictly-dominating idom chain: exact set of all dominators of bb. */
    uint32_t bc = f->block_count ? f->block_count : 1;
    for (const IrBlock *sb = bb; sb && sb->id < bc; sb = idom[sb->id]) {
        if (sb->preds.count != 1) continue;
        IrBlock *db = sb->preds.items[0];
        if (!db || db == bb || !db->last || db->last->op != IR_COND_BR_OP ||
            db->last->at.succ_count != 2) {
            continue;
        }
        for (uint32_t s = 0; s < 2; s++) {
            if (db->last->at.succs[s].block != sb) continue;
            int r = eval_cond_against_fact(cond, db->last->operands[0], s == 0);
            if (r >= 0) return r;
        }
    }

    if (base && base->def && base->def->op == IR_BUILTIN_OP && base->def->operand_count == 2) {
        bool is_or = sv_eq_cstr(base->def->at.text, "or_Int1");
        bool is_and = sv_eq_cstr(base->def->at.text, "and_Int1");
        if (is_or || is_and) {
            int l = eval_cond_against_doms(f, idom, bb, base->def->operands[0], depth + 1u);
            int r = eval_cond_against_doms(f, idom, bb, base->def->operands[1], depth + 1u);
            int res = -1;
            if (is_or) {
                if (l == 1 || r == 1) res = 1;
                else if (l == 0 && r == 0) res = 0;
            } else {
                if (l == 0 || r == 0) res = 0;
                else if (l == 1 && r == 1) res = 1;
            }
            if (res >= 0) return flip ? !res : res;
        }
    }
    return -1;
}

/* Check if a short prefix before a switch_enum on a single trivial param is
 * pure, non-trapping, and param-independent so it can be sunk into the two
 * unique-pred successors, exposing Case B4 jump threading. */
static bool is_pure_sinkable_before_sw(const IrInst *i, const IrValue *sw_param) {
    if (!i || i->result_count > 1 || i->operand_count > 8) return false;
    for (uint32_t k = 0; k < i->operand_count; k++) {
        if (i->operands[k] == sw_param) return false;
    }
    switch (i->op) {
    case IR_DEBUG_VALUE_OP:
    case IR_INTEGER_LITERAL_OP:
    case IR_FLOAT_LITERAL_OP:
    case IR_STRUCT_OP:
    case IR_STRUCT_EXTRACT_OP:
    case IR_TUPLE_OP:
    case IR_TUPLE_EXTRACT_OP:
        return true;
    case IR_BUILTIN_OP: {
        IrBuiltin bid = ir_find_builtin(i->at.text);
        return bid == IR_BI_ADD || bid == IR_BI_SUB || bid == IR_BI_MUL ||
               bid == IR_BI_AND || bid == IR_BI_OR || bid == IR_BI_XOR ||
               bid == IR_BI_SHL || bid == IR_BI_LSHR || bid == IR_BI_ASHR ||
               bid == IR_BI_ZEXT || bid == IR_BI_SEXT || bid == IR_BI_TRUNC ||
               bid == IR_BI_BITCAST || bid == IR_BI_CMP;
    }
    default:
        return false;
    }
}

static bool sink_prefix_before_switch_enum(IrFunc *f, IrBlock *jb, IrInst *jt,
                                           IrDom *dom, Arena *arena) {
    if (!f || !jb || !jt || !dom || jt->op != IR_SWITCH_ENUM_OP ||
        jb->first == jt || jb->params.count != 1 ||
        jb->params.items[0]->own != IR_NONE || jb->params.items[0]->is_addr ||
        jb->params.items[0]->uses != 1u || jt->operands[0] != jb->params.items[0] ||
        jt->at.case_count != 2 || jt->at.succ_count != 2 ||
        jt->at.succs[0].count != 0 || jt->at.succs[1].count != 0)
        return false;
    IrBlock *s0 = jt->at.succs[0].block, *s1 = jt->at.succs[1].block;
    if (!s0 || !s1 || s0 == s1 || s0 == jb || s1 == jb ||
        s0->preds.count != 1 || s1->preds.count != 1 || !s0->first || !s1->first)
        return false;
    IrInst *pfx[6];
    uint32_t npfx = 0;
    const IrValue *swp = jb->params.items[0];
    for (IrInst *i = jb->first; i != jt; i = i->next) {
        if (npfx >= 6 || !is_pure_sinkable_before_sw(i, swp)) return false;
        pfx[npfx++] = i;
    }
    if (!npfx) return false;
    bool any_enum_pred = false;
    for (uint32_t pi = 0; pi < jb->preds.count; pi++) {
        IrBlock *pb = jb->preds.items[pi];
        if (!pb || !pb->last || pb->last->op != IR_BR_OP ||
            pb->last->at.succ_count != 1 || pb->last->at.succs[0].block != jb ||
            pb->last->operand_count != 1)
            continue;
        IrValue *arg = pb->last->operands[0];
        if (arg && !arg->is_addr && arg->own == IR_NONE && arg->def &&
            arg->def->op == IR_ENUM_OP && arg->def->at.decl)
            any_enum_pred = true;
    }
    if (!any_enum_pred) return false;
    for (uint32_t k = 0; k < npfx; k++) {
        if (!pfx[k]->result_count) continue;
        const IrValue *rv = pfx[k]->results[0];
        if (!rv->uses) continue;
        for (uint32_t bi = 0; bi < f->blocks.count; bi++) {
            IrBlock *ub = f->blocks.items[bi];
            for (const IrInst *ui = ub->first; ui; ui = ui->next) {
                for (uint32_t oi = 0; oi < ui->operand_count; oi++) {
                    if (ui->operands[oi] != rv) continue;
                    if (ub == jb) {
                        bool later = false;
                        for (uint32_t m = k + 1; m < npfx; m++)
                            if (pfx[m] == ui) { later = true; break; }
                        if (!later) return false;
                        continue;
                    }
                    if (!ir_dominates(dom, s0, ub) && !ir_dominates(dom, s1, ub))
                        return false;
                }
            }
        }
        for (uint32_t si = 0; si < f->scopes.count; si++) {
            if (f->scopes.items[si]->value == rv) return false;
        }
    }
    uint32_t orig_vc = f->value_count;
    IrValue **map0 = ONE_NEW_N(arena, IrValue *, orig_vc + npfx + 1);
    IrValue **map1 = ONE_NEW_N(arena, IrValue *, orig_vc + npfx + 1);
    IrInst *ins0 = s0->first, *ins1 = s1->first;
    for (uint32_t k = 0; k < npfx; k++) {
        IrInst *src = pfx[k];
        IrValue *ops0[8], *ops1[8];
        for (uint32_t oi = 0; oi < src->operand_count; oi++) {
            IrValue *v = src->operands[oi];
            ops0[oi] = (v->id < orig_vc && map0[v->id]) ? map0[v->id] : v;
            ops1[oi] = (v->id < orig_vc && map1[v->id]) ? map1[v->id] : v;
        }
        const Ty *rty = src->result_count ? src->results[0]->ty : NULL;
        bool need_rty = src->op == IR_BUILTIN_OP && src->result_count == 1;
        IrInst *c0 = ir_insert_before(ins0, src->op, ops0, src->operand_count, &src->at,
                                      need_rty ? &rty : NULL, need_rty ? 1u : 0u);
        IrInst *c1 = ir_insert_before(ins1, src->op, ops1, src->operand_count, &src->at,
                                      need_rty ? &rty : NULL, need_rty ? 1u : 0u);
        if (src->result_count && c0 && c0->result_count && src->results[0]->id < orig_vc)
            map0[src->results[0]->id] = c0->results[0];
        if (src->result_count && c1 && c1->result_count && src->results[0]->id < orig_vc)
            map1[src->results[0]->id] = c1->results[0];
    }
    for (uint32_t bi = 0; bi < f->blocks.count; bi++) {
        IrBlock *ub = f->blocks.items[bi];
        if (ub == jb) continue;
        bool in0 = ir_dominates(dom, s0, ub);
        bool in1 = ir_dominates(dom, s1, ub);
        if (!in0 && !in1) continue;
        IrValue **mp = in0 ? map0 : map1;
        for (IrInst *ui = ub->first; ui; ui = ui->next) {
            for (uint32_t oi = 0; oi < ui->operand_count; oi++) {
                IrValue *v = ui->operands[oi];
                if (v->id < orig_vc && mp[v->id]) {
                    v->uses--;
                    ui->operands[oi] = mp[v->id];
                    mp[v->id]->uses++;
                }
            }
        }
    }
    for (int k = (int)npfx - 1; k >= 0; k--) ir_remove(pfx[k]);
    return true;
}

static bool jump_thread_correlated_branches(IrFunc *f, Arena *arena) {
    if (f->blocks.count < 3) return false;
    IrDom *dom = NULL;
    bool *non_esc_reused = NULL;
    bool changed = dom_correlate_enums_and_extracts(f, arena, &dom, &non_esc_reused);
    if (!dom) {
        ir_preds(f);
        dom = ir_dom(f, arena);
    }
    IrBlock **idom = build_idom_array(f, dom, arena);

    /* A. Fold any cond_br dominated by a correlated branch edge (including Int1 and/or trees),
     *    and delete provably dead cond_fail instructions. */
    bool a_changed = false;
    for (uint32_t b = 0; b < f->blocks.count; b++) {
        IrBlock *bb = f->blocks.items[b];
        for (IrInst *i = bb->first; i; ) {
            IrInst *next = i->next;
            if (i->op == IR_COND_FAIL_OP && i->operand_count == 1) {
                if (eval_cond_against_doms(f, (const IrBlock *const *)idom, bb, i->operands[0], 0u) == 0) {
                    ir_remove(i);
                    a_changed = true;
                }
            }
            i = next;
        }
        if (b == 0) continue;
        IrInst *term = bb->last;
        if (!term || term->op != IR_COND_BR_OP || term->at.succ_count != 2) continue;
        int known = eval_cond_against_doms(f, (const IrBlock *const *)idom, bb, term->operands[0], 0u);
        if (known >= 0) {
            const IrSucc *s = &term->at.succs[known ? 0 : 1];
            replace_term_with_br(f, term, s->block, term->operands + s->first, s->count);
            a_changed = true;
        }
    }
    if (a_changed) {
        changed = true;
        ir_preds(f);
        ir_opt_cfg_remove_unreachable(f, arena);
    }

    /* B. Thread predecessor edges across single-use-safe join blocks ending in
     * cond_br (parameter or correlated predicate), switch_value, or switch_enum. */
    bool *pinned_block = build_pinned_blocks(f, arena);
    bool *non_esc = non_esc_reused ? non_esc_reused : compute_non_escaping_stacks(f, arena);
    bool b_changed = false;
    for (uint32_t b = 1; b < f->blocks.count; b++) {
        IrBlock *jb = f->blocks.items[b];
        if (pinned_block[jb->id] || !jb->last) continue;
        IrInst *jt = jb->last;
        if (jt->op != IR_COND_BR_OP && jt->op != IR_SWITCH_VALUE_OP &&
            jt->op != IR_SWITCH_ENUM_OP && jt->op != IR_SWITCH_ENUM_ADDR_OP) continue;
        const IrValue *b5_load_addr = NULL;
        bool is_addr_proj = ((jt->op == IR_SWITCH_ENUM_OP || jt->op == IR_SWITCH_ENUM_ADDR_OP) &&
                             jb->params.count == 0 &&
                             block_is_load_or_addr_proj_switch(f, jb, &b5_load_addr));
        if (!block_is_threadable_pure(jb) && !is_addr_proj) continue;
        bool defs_inside = block_defs_only_used_inside(jb, true);
        bool is_b5_cand = (jt->op == IR_SWITCH_ENUM_OP || jt->op == IR_SWITCH_ENUM_ADDR_OP) &&
                          jb->params.count == 0 && (jb->first == jt || is_addr_proj) &&
                          jt->operand_count == 1 && jt->at.case_count == jt->at.succ_count;
        bool is_b3p_cand = (jt->op == IR_COND_BR_OP && jb->first == jt &&
                            jb->params.count >= 1u && jb->params.count <= 4u &&
                            jb->preds.count == 2u && jt->at.succ_count == 2u &&
                            jt->at.succs[0].count == 0 && jt->at.succs[1].count == 0);
        bool is_b4s_cand = (jt->op == IR_SWITCH_ENUM_OP && jb->params.count == 1u &&
                            jb->first != jt && jb->params.items[0]->own == IR_NONE &&
                            !jb->params.items[0]->is_addr && jb->params.items[0]->uses == 1u &&
                            jt->operands[0] == jb->params.items[0] &&
                            jt->at.case_count == 2u && jt->at.succ_count == 2u);
        if (!defs_inside && !is_b5_cand && !is_b3p_cand && !is_b4s_cand) continue;

        /* Require no edge of jb forwards a jb-local value (relaxed per-successor for Case B5). */
        bool edge_ok = true;
        for (uint32_t s = 0; s < jt->at.succ_count && edge_ok; s++) {
            IrSucc *es = &jt->at.succs[s];
            if (es->block == jb) {
                edge_ok = false;
                break;
            }
            for (uint32_t k = 0; k < es->count; k++) {
                const IrValue *ev = jt->operands[es->first + k];
                const IrBlock *db = ev->def ? ev->def->block : ev->block;
                if (db == jb || ev->own != IR_NONE) {
                    edge_ok = false;
                    break;
                }
            }
        }
        if (!edge_ok && !is_b5_cand) continue;

        /* Case B5: Parameter-less pure switch_enum / switch_enum_addr block (with
         * optional pure address projections before it) whose discriminant is
         * known along a predecessor switch_enum / switch_enum_addr edge.
         * Supports per-successor threading even when another successor uses jb-local defs. */
        if (is_b5_cand) {
            const IrValue *ev = jt->operands[0];
            const IrValue *query_ev = b5_load_addr ? b5_load_addr : ev;
            bool is_addr = (jt->op == IR_SWITCH_ENUM_ADDR_OP);
            for (uint32_t pi = 0; pi < jb->preds.count; pi++) {
                IrBlock *pb = jb->preds.items[pi];
                if (!pb || pb == jb || !pb->last) continue;
                IrInst *pt = pb->last;
                if (pt->op != IR_SWITCH_ENUM_OP && pt->op != IR_SWITCH_ENUM_ADDR_OP &&
                    pt->op != IR_COND_BR_OP && pt->op != IR_BR_OP)
                    continue;
                for (uint32_t es = 0; es < pt->at.succ_count; es++) {
                    if (pt->at.succs[es].block != jb || pt->at.succs[es].count != 0) continue;
                    const Dcl *kdecl = NULL;
                    IrValue *kpl = NULL;
                    if (!known_enum_on_edge(f, non_esc, pb, jb, query_ev, &kdecl, &kpl) || !kdecl) continue;
                    /* For load+switch_enum trampolines, restrict edge-splitting to zero-param
                     * successors or small trivial scalar payloads (never large by-value structs). */
                    if (b5_load_addr && !is_addr &&
                        !is_small_trivial_enum_payload(f, kdecl, ev->ty))
                        continue;
                    int pick = -1, def = -1;
                    for (uint32_t c = 0; c < jt->at.case_count; c++) {
                        if (jt->at.cases[c].is_default) def = (int)c;
                        else if (jt->at.cases[c].decl == kdecl) {
                            pick = (int)c;
                            break;
                        }
                    }
                    bool is_def = false;
                    if (pick < 0) {
                        pick = def;
                        is_def = true;
                    }
                    if (pick < 0) continue;
                    const IrSucc *s = &jt->at.succs[pick];
                    IrBlock *dst = s->block;
                    if (!dst || dst == jb) continue;
                    if ((!defs_inside || !edge_ok) &&
                        !succ_safe_to_bypass_jb(f, jb, s, jt, arena))
                        continue;
                    if (dst->params.count == 0 && s->count == 0) {
                        pt->at.succs[es].block = dst;
                        b_changed = true;
                    } else if (pt->op == IR_BR_OP && pt->at.succ_count == 1) {
                        if (dst->params.count == s->count) {
                            replace_term_with_br(f, pt, dst, jt->operands + s->first, s->count);
                            b_changed = true;
                            break;
                        } else if (!is_addr && dst->params.count == s->count + 1u) {
                            IrValue *lead = is_def ? (IrValue *)ev : kpl;
                            const IrBlock *lead_db = lead ? (lead->def ? lead->def->block : lead->block) : jb;
                            if (lead && lead_db != jb && lead->ty == dst->params.items[0]->ty &&
                                !lead->is_addr && lead->own == IR_NONE) {
                                IrValue **args = ONE_NEW_N(arena, IrValue *, s->count + 1u);
                                args[0] = lead;
                                for (uint32_t k = 0; k < s->count; k++)
                                    args[k + 1u] = jt->operands[s->first + k];
                                replace_term_with_br(f, pt, dst, args, s->count + 1u);
                                b_changed = true;
                                break;
                            }
                        }
                    }
                }
            }
            continue;
        }
        /* Case B3p: Trivial pass-through 2-pred join ending immediately in cond_br
         * whose condition resolves oppositely on the two incoming edges and whose
         * successors each have jb as their sole predecessor. */
        if (jt->op == IR_COND_BR_OP && jb->first == jt &&
            jb->params.count >= 1u && jb->params.count <= 4u &&
            jb->preds.count == 2u && jt->at.succ_count == 2u &&
            jt->at.succs[0].count == 0 && jt->at.succs[1].count == 0) {
            if (a_changed || b_changed) {
                ir_preds(f);
                dom = ir_dom(f, arena);
            }
            IrBlock *dst_t = jt->at.succs[0].block;
            IrBlock *dst_f = jt->at.succs[1].block;
            IrBlock *p0 = jb->preds.count == 2u ? jb->preds.items[0] : NULL;
            IrBlock *p1 = jb->preds.count == 2u ? jb->preds.items[1] : NULL;
            bool ok_p = (dom && dst_t && dst_f && dst_t != dst_f && dst_t != jb && dst_f != jb &&
                         p0 && p1 && p0 != p1 && p0 != jb && p1 != jb &&
                         dst_t->preds.count == 1u && dst_t->preds.items[0] == jb &&
                         dst_f->preds.count == 1u && dst_f->preds.items[0] == jb &&
                         dst_t->params.count == 0 && dst_f->params.count == 0 &&
                         p0->last && p0->last->op == IR_BR_OP && p0->last->at.succ_count == 1 &&
                         p0->last->at.succs[0].block == jb && p0->last->operand_count == jb->params.count &&
                         p1->last && p1->last->op == IR_BR_OP && p1->last->at.succ_count == 1 &&
                         p1->last->at.succs[0].block == jb && p1->last->operand_count == jb->params.count);
            int k0 = ok_p ? known_cond_on_edge(p0, jb, jt->operands[0], dom) : -1;
            int k1 = ok_p ? known_cond_on_edge(p1, jb, jt->operands[0], dom) : -1;
            if (ok_p && ((k0 == 1 && k1 == 0) || (k0 == 0 && k1 == 1))) {
                IrBlock *pb_t = (k0 == 1) ? p0 : p1;
                IrBlock *pb_f = (k0 == 1) ? p1 : p0;
                for (uint32_t pk = 0; pk < jb->params.count && ok_p; pk++) {
                    IrValue *jp = jb->params.items[pk];
                    if (jp->own != IR_NONE || jp->is_addr || jp == jt->operands[0]) { ok_p = false; break; }
                    IrValue *at = pb_t->last->operands[pk];
                    IrValue *af = pb_f->last->operands[pk];
                    if (!at || !af || at->ty != jp->ty || af->ty != jp->ty) { ok_p = false; break; }
                    if (at->own != IR_NONE || af->own != IR_NONE) { ok_p = false; break; }
                    const IrBlock *dt = at->def ? at->def->block : at->block;
                    const IrBlock *df = af->def ? af->def->block : af->block;
                    if (dt == jb || df == jb) { ok_p = false; break; }
                }
                /* Verify every use of jb's params is dominated by dst_t or dst_f. */
                if (ok_p) {
                    for (uint32_t bb_i = 0; bb_i < f->blocks.count && ok_p; bb_i++) {
                        IrBlock *ub = f->blocks.items[bb_i];
                        bool dom_t = ir_dominates(dom, dst_t, ub);
                        bool dom_f = ir_dominates(dom, dst_f, ub);
                        for (const IrInst *ui = ub->first; ui && ok_p; ui = ui->next) {
                            for (uint32_t n = 0; n < ui->operand_count; n++) {
                                for (uint32_t pk = 0; pk < jb->params.count; pk++) {
                                    if (ui->operands[n] == jb->params.items[pk] && !dom_t && !dom_f) {
                                        ok_p = false;
                                        break;
                                    }
                                }
                                if (!ok_p) break;
                            }
                        }
                    }
                }
                if (ok_p) {
                    for (uint32_t bb_i = 0; bb_i < f->blocks.count; bb_i++) {
                        IrBlock *ub = f->blocks.items[bb_i];
                        bool dom_t = ir_dominates(dom, dst_t, ub);
                        bool dom_f = ir_dominates(dom, dst_f, ub);
                        if (!dom_t && !dom_f) continue;
                        for (IrInst *ui = ub->first; ui; ui = ui->next) {
                            for (uint32_t n = 0; n < ui->operand_count; n++) {
                                for (uint32_t pk = 0; pk < jb->params.count; pk++) {
                                    if (ui->operands[n] == jb->params.items[pk]) {
                                        IrValue *rep = dom_t ? pb_t->last->operands[pk] : pb_f->last->operands[pk];
                                        jb->params.items[pk]->uses--;
                                        rep->uses++;
                                        ui->operands[n] = rep;
                                    }
                                }
                            }
                        }
                    }
                    replace_term_with_br(f, pb_t->last, dst_t, NULL, 0);
                    replace_term_with_br(f, pb_f->last, dst_f, NULL, 0);
                    b_changed = true;
                    break;
                }
            }
        }
        if (is_b4s_cand && edge_ok && sink_prefix_before_switch_enum(f, jb, jt, dom, arena)) {
            defs_inside = block_defs_only_used_inside(jb, true);
            b_changed = true;
        }
        if (!defs_inside || !edge_ok) continue;

        /* Case B1: cond_br with 1 trivial param (direct, struct_extract Bool, xor_Int1). */
        if (jt->op == IR_COND_BR_OP && jb->params.count == 1 &&
            jb->params.items[0]->own == IR_NONE && jb->params.items[0]->uses == 1u) {
            IrValue *jp = jb->params.items[0];
            bool flip = false;
            bool match = false;
            if (jb->first == jt && jt->operands[0] == jp) {
                match = true;
            } else if (jb->first && jb->first->next == jt &&
                       jb->first->op == IR_STRUCT_EXTRACT_OP &&
                       jb->first->operand_count == 1 && jb->first->operands[0] == jp &&
                       jb->first->result_count == 1 && jb->first->results[0] == jt->operands[0] &&
                       jb->first->results[0]->uses == 1u && is_i1_ty(jt->operands[0]->ty) &&
                       is_swift_bool_ty(jp->ty)) {
                match = true;
            } else if (jb->first && jb->first->next == jt &&
                       jb->first->op == IR_BUILTIN_OP &&
                       sv_eq_cstr(jb->first->at.text, "xor_Int1") &&
                       jb->first->operand_count == 2 &&
                       jb->first->result_count == 1 && jb->first->results[0] == jt->operands[0] &&
                       jb->first->results[0]->uses == 1u) {
                uint64_t kv = 0;
                if (jb->first->operands[0] == jp &&
                    get_int_const(jb->first->operands[1], &kv, NULL) && kv == 1u) {
                    match = true;
                    flip = true;
                } else if (jb->first->operands[1] == jp &&
                           get_int_const(jb->first->operands[0], &kv, NULL) && kv == 1u) {
                    match = true;
                    flip = true;
                }
            }
            if (match) {
                for (uint32_t pi = 0; pi < jb->preds.count; pi++) {
                    IrBlock *pb = jb->preds.items[pi];
                    IrInst *pt = pb ? pb->last : NULL;
                    if (!pt || pt->op != IR_BR_OP || pt->at.succ_count != 1 ||
                        pt->at.succs[0].block != jb || pt->operand_count != 1) {
                        continue;
                    }
                    IrValue *arg = pt->operands[0];
                    int known = known_cond_on_edge(pb, jb, arg, dom);
                    if (known < 0) continue;
                    int eff = flip ? !known : known;
                    const IrSucc *s = &jt->at.succs[eff ? 0 : 1];
                    replace_term_with_br(f, pt, s->block, jt->operands + s->first, s->count);
                    b_changed = true;
                }
                continue;
            }
        }

        /* Case B2: switch_value with 1 trivial single-use param. */
        if (jt->op == IR_SWITCH_VALUE_OP && jb->params.count == 1 &&
            jb->first == jt && jb->params.items[0]->own == IR_NONE &&
            jb->params.items[0]->uses == 1u && jt->operands[0] == jb->params.items[0] &&
            jt->at.case_count == jt->at.succ_count) {
            for (uint32_t pi = 0; pi < jb->preds.count; pi++) {
                IrBlock *pb = jb->preds.items[pi];
                IrInst *pt = pb ? pb->last : NULL;
                if (!pt || pt->op != IR_BR_OP || pt->at.succ_count != 1 ||
                    pt->at.succs[0].block != jb || pt->operand_count != 1) {
                    continue;
                }
                uint64_t val = 0;
                uint32_t bits = 0;
                if (!get_int_const(pt->operands[0], &val, &bits)) continue;
                int pick = -1, def = -1;
                uint64_t mask = width_mask(bits);
                for (uint32_t c = 0; c < jt->at.case_count; c++) {
                    if (jt->at.cases[c].is_default) def = (int)c;
                    else if ((jt->at.cases[c].number & mask) == val) {
                        pick = (int)c;
                        break;
                    }
                }
                if (pick < 0) pick = def;
                if (pick < 0) continue;
                const IrSucc *s = &jt->at.succs[pick];
                replace_term_with_br(f, pt, s->block, jt->operands + s->first, s->count);
                b_changed = true;
            }
            continue;
        }

        /* Case B4: switch_enum with 1 trivial single-use param. */
        if (jt->op == IR_SWITCH_ENUM_OP && jb->params.count == 1 &&
            jb->first == jt && jb->params.items[0]->own == IR_NONE &&
            !jb->params.items[0]->is_addr && jb->params.items[0]->uses == 1u &&
            jt->operands[0] == jb->params.items[0] &&
            jt->at.case_count == jt->at.succ_count) {
            for (uint32_t pi = 0; pi < jb->preds.count; pi++) {
                IrBlock *pb = jb->preds.items[pi];
                IrInst *pt = pb ? pb->last : NULL;
                if (!pt || pt->op != IR_BR_OP || pt->at.succ_count != 1 ||
                    pt->at.succs[0].block != jb || pt->operand_count != 1) {
                    continue;
                }
                IrValue *arg = pt->operands[0];
                if (!arg || arg->is_addr || arg->own != IR_NONE || !arg->def ||
                    arg->def->op != IR_ENUM_OP || !arg->def->at.decl) {
                    continue;
                }
                const Dcl *cdecl = arg->def->at.decl;
                IrValue *pl = (arg->def->operand_count == 1 &&
                               !arg->def->operands[0]->is_addr &&
                               arg->def->operands[0]->own == IR_NONE)
                                  ? arg->def->operands[0]
                                  : NULL;
                int pick = -1, def = -1;
                for (uint32_t c = 0; c < jt->at.case_count; c++) {
                    if (jt->at.cases[c].is_default) def = (int)c;
                    else if (jt->at.cases[c].decl == cdecl) {
                        pick = (int)c;
                        break;
                    }
                }
                bool is_def = false;
                if (pick < 0) {
                    pick = def;
                    is_def = true;
                }
                if (pick < 0) continue;
                const IrSucc *s = &jt->at.succs[pick];
                IrBlock *dst = s->block;
                if (dst && dst->params.count == s->count) {
                    replace_term_with_br(f, pt, dst, jt->operands + s->first, s->count);
                    b_changed = true;
                } else if (dst && dst->params.count == s->count + 1u) {
                    IrValue *lead = is_def ? arg : pl;
                    if (lead && lead->ty == dst->params.items[0]->ty &&
                        !lead->is_addr && lead->own == IR_NONE) {
                        IrValue **args = ONE_NEW_N(arena, IrValue *, s->count + 1u);
                        args[0] = lead;
                        for (uint32_t k = 0; k < s->count; k++)
                            args[k + 1u] = jt->operands[s->first + k];
                        replace_term_with_br(f, pt, dst, args, s->count + 1u);
                        b_changed = true;
                    }
                }
            }
            continue;
        }

        /* Case B3: Parameter-less block whose cond_br is known on a pred edge. */
        if (jt->op == IR_COND_BR_OP && jb->params.count == 0) {
            for (uint32_t pi = 0; pi < jb->preds.count; pi++) {
                IrBlock *pb = jb->preds.items[pi];
                if (!pb || pb == jb || !pb->last) continue;
                IrInst *pt = pb->last;
                if (pt->op == IR_BR_OP && pt->at.succ_count == 1 &&
                    pt->at.succs[0].block == jb) {
                    int known = known_cond_on_edge(pb, jb, jt->operands[0], dom);
                    if (known < 0) continue;
                    const IrSucc *s = &jt->at.succs[known ? 0 : 1];
                    replace_term_with_br(f, pt, s->block, jt->operands + s->first, s->count);
                    b_changed = true;
                } else if (pt->op == IR_COND_BR_OP && pt->at.succ_count == 2) {
                    for (uint32_t es = 0; es < 2; es++) {
                        if (pt->at.succs[es].block != jb || pt->at.succs[es].count != 0) continue;
                        int known = eval_cond_against_fact(jt->operands[0], pt->operands[0], es == 0);
                        if (known < 0) continue;
                        const IrSucc *s = &jt->at.succs[known ? 0 : 1];
                        if (s->count != 0) continue;
                        pt->at.succs[es].block = s->block;
                        b_changed = true;
                    }
                }
            }
        }
    }

    if (b_changed) {
        ir_preds(f);
        ir_opt_cfg_remove_unreachable(f, arena);
        changed = true;
    }
    return changed;
}

bool ir_opt_cfg_jump_thread(IrModule *m, IrFunc *f, Arena *arena) {
    (void)m;
    if (!f || f->is_declaration || f->refused || !f->blocks.count) return false;
    return jump_thread_correlated_branches(f, arena);
}

/* =========================================================================
 * Pass 6: Immutable Global Integer Folding, Equatable.~= Lowering, and
 *         Equality-Chain -> switch_value Folding
 * ========================================================================= */

static bool is_single_field_int_ty(OneCx *cx, const Ty *ty, uint32_t *bits_out,
                                   const Ty **builtin_out, const Dcl **field_out) {
    if (!ty) return false;
    uint32_t bits = 0;
    if (scalar_int_bits(ty, &bits)) {
        if (bits_out) *bits_out = bits;
        if (builtin_out) *builtin_out = ty;
        if (field_out) *field_out = NULL;
        return true;
    }
    if (!cx || !ty_is(ty, TY_NOMINAL)) return false;
    const Dcl *d = ty_decl(ty);
    if (!d || d->kind != DCL_STRUCT) return false;
    DclList fl;
    if (!dcl_fields(cx, d, &fl) || fl.count != 1) return false;
    const Ty *ft = ty_of_member(cx, ty, fl.items[0], NULL);
    if (!ft || !scalar_int_bits(ft, &bits)) return false;
    if (bits_out) *bits_out = bits;
    if (builtin_out) *builtin_out = ft;
    if (field_out) *field_out = fl.items[0];
    return true;
}

static bool is_swift_std_int_or_bool_ty(OneCx *cx, const Ty *ty, uint32_t *bits_out,
                                        const Ty **builtin_out, const Dcl **field_out) {
    if (!ty || !ty_is(ty, TY_NOMINAL)) return false;
    const Dcl *d = ty_decl(ty);
    if (!d || d->kind != DCL_STRUCT || !d->parent || !sv_eq_cstr(d->parent->name, "Swift"))
        return false;
    StrView n = d->name;
    bool known = sv_eq_cstr(n, "Int") || sv_eq_cstr(n, "UInt") ||
                 sv_eq_cstr(n, "Int64") || sv_eq_cstr(n, "UInt64") ||
                 sv_eq_cstr(n, "Int32") || sv_eq_cstr(n, "UInt32") ||
                 sv_eq_cstr(n, "Int16") || sv_eq_cstr(n, "UInt16") ||
                 sv_eq_cstr(n, "Int8") || sv_eq_cstr(n, "UInt8") ||
                 sv_eq_cstr(n, "Bool");
    if (!known) return false;
    return is_single_field_int_ty(cx, ty, bits_out, builtin_out, field_out);
}

static const IrValue *strip_trivial_struct_wrap(const IrValue *v) {
    for (uint32_t depth = 0; depth < 8 && v && v->def; depth++) {
        const IrInst *d = v->def;
        if (d->op == IR_STRUCT_EXTRACT_OP && d->operand_count == 1 && d->operands[0]->def) {
            const IrInst *s = d->operands[0]->def;
            if (s->op == IR_STRUCT_OP && s->operand_count == 1) {
                v = s->operands[0];
                continue;
            }
        }
        break;
    }
    return v;
}

static bool get_const_int_unwrapped(const IrValue *v, uint64_t *val_out, uint32_t *bits_out) {
    v = strip_trivial_struct_wrap(v);
    for (uint32_t depth = 0; depth < 4 && v && v->def; depth++) {
        if (v->def->op == IR_STRUCT_OP && v->def->operand_count == 1 &&
            v->own == IR_NONE && !v->is_addr) {
            v = strip_trivial_struct_wrap(v->def->operands[0]);
            continue;
        }
        break;
    }
    return get_int_const(v, val_out, bits_out);
}

typedef struct GlobalIntConst {
    const IrGlobal *global;
    uint64_t val;
    uint32_t bits;
    const Ty *builtin_ty;
    const Dcl *wrap_field;
} GlobalIntConst;

typedef ONE_VEC(GlobalIntConst) GlobalIntConstVec;

static bool is_builtin_int_lit_init_call(OneCx *cx, const IrInst *i,
                                         uint64_t *val_out, uint32_t *bits_out) {
    if (!i || i->op != IR_APPLY_OP || i->operand_count != 3 || i->result_count != 1)
        return false;
    if (i->at.flags & IR_F_THROWS) return false;
    const IrValue *callee = i->operands[0];
    if (!callee || !callee->def || callee->def->op != IR_FUNCTION_REF_OP ||
        !callee->def->at.func || !callee->def->at.func->symbol)
        return false;
    const char *sym = callee->def->at.func->symbol;
    bool is_lit_init = (strstr(sym, "22_builtinIntegerLiteral") != NULL &&
                        strstr(sym, "tcfC") != NULL) ||
                       (strcmp(sym, "$sSb22_builtinBooleanLiteralSbBi1__tcfC") == 0);
    if (!is_lit_init) return false;
    uint32_t bits = 0;
    const Ty *builtin_ty = NULL;
    const Dcl *wrap_field = NULL;
    if (!is_swift_std_int_or_bool_ty(cx, i->results[0]->ty, &bits, &builtin_ty, &wrap_field))
        return false;
    const IrValue *lit = i->operands[1];
    if (!lit || !lit->def || lit->def->op != IR_INTEGER_LITERAL_OP) return false;
    StrView s = lit->def->at.text;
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
    if (val_out) *val_out = val & mask;
    if (bits_out) *bits_out = bits;
    return true;
}

static bool is_safe_entry_init_inst(OneCx *cx, const IrInst *i) {
    if (!i) return false;
    if (ir_op_info[i->op].flags & IR_OPF_TERM) return false;
    if (i->op == IR_APPLY_OP)
        return is_builtin_int_lit_init_call(cx, i, NULL, NULL);
    if (ir_may_call(i) || ir_may_suspend(i) || ir_may_yield(i)) return false;
    switch (i->op) {
    case IR_ALLOC_GLOBAL_OP:
    case IR_GLOBAL_ADDR_OP:
    case IR_INTEGER_LITERAL_OP:
    case IR_FUNCTION_REF_OP:
    case IR_METATYPE_OP:
    case IR_STRUCT_OP:
    case IR_TUPLE_OP:
    case IR_STORE_OP:
    case IR_DEBUG_VALUE_OP:
    case IR_FIX_LIFETIME_OP:
    case IR_ALLOC_STACK_OP:
    case IR_DEALLOC_STACK_OP:
        return true;
    default:
        return false;
    }
}

static bool global_only_read_in_module(const IrModule *m, const IrGlobal *g,
                                       const IrInst *allowed_store) {
    for (uint32_t fi = 0; fi < m->funcs.count; fi++) {
        const IrFunc *fn = m->funcs.items[fi];
        if (!fn || fn->is_declaration) continue;
        for (uint32_t bi = 0; bi < fn->blocks.count; bi++) {
            const IrBlock *bb = fn->blocks.items[bi];
            for (const IrInst *i = bb->first; i; i = i->next) {
                if (i->op == IR_GLOBAL_INIT_ADDR_OP && i->at.global == g)
                    return false;
                if (i->op != IR_GLOBAL_ADDR_OP || i->at.global != g || i->result_count != 1)
                    continue;
                const IrValue *addr = i->results[0];
                /* Check every direct user of this global_addr result across fn. */
                for (uint32_t bj = 0; bj < fn->blocks.count; bj++) {
                    for (const IrInst *u = fn->blocks.items[bj]->first; u; u = u->next) {
                        for (uint32_t n = 0; n < u->operand_count; n++) {
                            if (u->operands[n] != addr) continue;
                            if (u == allowed_store && n == 1 && u->op == IR_STORE_OP &&
                                (u->at.flags & IR_F_TRIVIAL)) {
                                continue;
                            }
                            if (u->op == IR_LOAD_OP && n == 0 && (u->at.flags & IR_F_TRIVIAL))
                                continue;
                            if (u->op == IR_COPY_ADDR_OP && n == 0 && u->operand_count == 2 &&
                                u->operands[1] != addr && !(u->at.flags & IR_F_TAKE))
                                continue;
                            if (u->op == IR_DEBUG_VALUE_OP || u->op == IR_FIX_LIFETIME_OP)
                                continue;
                            if (u->op == IR_BEGIN_ACCESS_OP && n == 0 &&
                                u->at.number == IR_ACCESS_READ && u->result_count == 1) {
                                const IrValue *acc = u->results[0];
                                for (uint32_t bk = 0; bk < fn->blocks.count; bk++) {
                                    for (const IrInst *au = fn->blocks.items[bk]->first; au; au = au->next) {
                                        for (uint32_t m_idx = 0; m_idx < au->operand_count; m_idx++) {
                                            if (au->operands[m_idx] != acc) continue;
                                            if (au->op == IR_LOAD_OP && m_idx == 0 &&
                                                (au->at.flags & IR_F_TRIVIAL))
                                                continue;
                                            if (au->op == IR_COPY_ADDR_OP && m_idx == 0 &&
                                                au->operand_count == 2 && au->operands[1] != acc &&
                                                !(au->at.flags & IR_F_TAKE))
                                                continue;
                                            if (au->op == IR_END_ACCESS_OP && m_idx == 0)
                                                continue;
                                            return false;
                                        }
                                    }
                                }
                                continue;
                            }
                            return false;
                        }
                    }
                }
            }
        }
    }
    return true;
}

static bool collect_const_globals(IrModule *m, const IrFunc *f, Arena *arena,
                                  GlobalIntConstVec *out) {
    if (!m || !f || !m->globals.count) return false;

    /* Collect globals actually referenced by `global_addr` inside `f`. */
    ONE_VEC(const IrGlobal *) wanted = {0};
    for (uint32_t b = 0; b < f->blocks.count; b++) {
        for (const IrInst *i = f->blocks.items[b]->first; i; i = i->next) {
            if (i->op != IR_GLOBAL_ADDR_OP || !i->at.global) continue;
            const IrGlobal *g = i->at.global;
            bool seen = false;
            for (uint32_t k = 0; k < wanted.count; k++) {
                if (wanted.items[k] == g) { seen = true; break; }
            }
            if (!seen) *ONE_PUSH(arena, &wanted) = g;
        }
    }
    if (!wanted.count) return false;

    /* Find the executable's entry function (`main` or `program_entry != NONE`). */
    const IrFunc *entry = NULL;
    for (uint32_t fi = 0; fi < m->funcs.count; fi++) {
        const IrFunc *fn = m->funcs.items[fi];
        if (!fn || fn->is_declaration || !fn->blocks.count) continue;
        if (fn->program_entry != IR_ENTRY_NONE ||
            (fn->symbol && strcmp(fn->symbol, "main") == 0)) {
            entry = fn;
            break;
        }
    }

    /* Candidate stores from entry's entry block before any call/branch/observe. */
    typedef struct EntryCand {
        const IrGlobal *g;
        const IrInst *store;
        uint64_t val;
        uint32_t bits;
        bool bad;
    } EntryCand;
    ONE_VEC(EntryCand) cands = {0};

    if (entry && entry->blocks.items[0]) {
        const IrBlock *eb = entry->blocks.items[0];
        for (const IrInst *i = eb->first; i; i = i->next) {
            if (!is_safe_entry_init_inst(m->cx, i)) break;
            if (i->op != IR_STORE_OP || i->operand_count != 2 || !(i->at.flags & IR_F_TRIVIAL))
                continue;
            const IrValue *dst = i->operands[1];
            if (!dst || !dst->def || dst->def->op != IR_GLOBAL_ADDR_OP || !dst->def->at.global)
                continue;
            const IrGlobal *g = dst->def->at.global;
            if (!g->is_let || g->is_declaration || g->addressor || g->init_once || g->is_static)
                continue;
            if (g->linkage == IR_EXTERNAL || g->linkage == IR_EXTERNAL_WEAK)
                continue;
            uint64_t val = 0;
            uint32_t bits = 0;
            if (!get_const_int_unwrapped(i->operands[0], &val, &bits) &&
                !(i->operands[0]->def &&
                  is_builtin_int_lit_init_call(m->cx, i->operands[0]->def, &val, &bits)))
                continue;
            bool found = false;
            for (uint32_t k = 0; k < cands.count; k++) {
                if (cands.items[k].g == g) {
                    cands.items[k].bad = true;
                    found = true;
                    break;
                }
            }
            if (!found) {
                *ONE_PUSH(arena, &cands) = (EntryCand){
                    .g = g, .store = i, .val = val, .bits = bits, .bad = false,
                };
            }
        }
    }

    for (uint32_t gi = 0; gi < wanted.count; gi++) {
        const IrGlobal *g = wanted.items[gi];
        if (!g || !g->is_let || g->is_declaration || g->addressor || g->init_once) continue;
        uint32_t bits = 0;
        const Ty *builtin_ty = NULL;
        const Dcl *wrap_field = NULL;
        if (!is_single_field_int_ty(m->cx, g->ty, &bits, &builtin_ty, &wrap_field))
            continue;
        uint32_t need = (bits + 7u) / 8u;
        if (g->is_static && g->bytes && g->byte_count >= need) {
            uint64_t val = 0;
            for (uint32_t k = 0; k < need; k++) val |= (uint64_t)g->bytes[k] << (k * 8u);
            val &= width_mask(bits);
            *ONE_PUSH(arena, out) = (GlobalIntConst){
                .global = g, .val = val, .bits = bits,
                .builtin_ty = builtin_ty, .wrap_field = wrap_field,
            };
            continue;
        }
        for (uint32_t k = 0; k < cands.count; k++) {
            const EntryCand *c = &cands.items[k];
            if (c->g != g || c->bad || c->bits != bits) continue;
            if (!global_only_read_in_module(m, g, c->store)) break;
            *ONE_PUSH(arena, out) = (GlobalIntConst){
                .global = g, .val = c->val & width_mask(bits), .bits = bits,
                .builtin_ty = builtin_ty, .wrap_field = wrap_field,
            };
            break;
        }
    }
    return out->count > 0;
}

static bool cfg_fold_const_globals(IrModule *m, IrFunc *f, Arena *arena) {
    if (!m || !f || f->is_declaration || f->refused || !f->blocks.count) return false;
    GlobalIntConstVec consts = {0};
    if (!collect_const_globals(m, f, arena, &consts)) return false;

    bool changed = false;
    ReplList rl = {0};
    ONE_VEC(IrInst *) dead = {0};

    for (uint32_t b = 0; b < f->blocks.count; b++) {
        for (IrInst *i = f->blocks.items[b]->first; i; i = i->next) {
            if (i->op != IR_LOAD_OP || i->operand_count != 1 || i->result_count != 1)
                continue;
            if (!(i->at.flags & IR_F_TRIVIAL) || i->results[0]->own != IR_NONE)
                continue;
            const IrValue *addr = i->operands[0];
            if (addr && addr->def && addr->def->op == IR_BEGIN_ACCESS_OP &&
                addr->def->at.number == IR_ACCESS_READ && addr->def->operand_count == 1) {
                addr = addr->def->operands[0];
            }
            if (!addr || !addr->def || addr->def->op != IR_GLOBAL_ADDR_OP || !addr->def->at.global)
                continue;
            const IrGlobal *g = addr->def->at.global;
            const GlobalIntConst *hit = NULL;
            for (uint32_t k = 0; k < consts.count; k++) {
                if (consts.items[k].global == g) { hit = &consts.items[k]; break; }
            }
            if (!hit) continue;
            if (i->results[0]->ty != g->ty) continue;
            IrValue *lit = emit_int_const(f, i, hit->builtin_ty, hit->bits, hit->val);
            if (!lit) continue;
            IrValue *rep = lit;
            if (hit->wrap_field) {
                IrInst *st = ir_insert_before(i, IR_STRUCT_OP, &lit, 1,
                                              &(IrAttrs){.ty = g->ty}, NULL, 0);
                if (!st || st->result_count != 1) continue;
                rep = st->results[0];
            }
            repl_add(arena, &rl, i->results[0], rep);
            *ONE_PUSH(arena, &dead) = i;
            changed = true;
        }
    }
    if (changed) {
        (void)repl_apply(f, arena, &rl);
        for (uint32_t k = 0; k < dead.count; k++) {
            IrInst *ld = dead.items[k];
            IrValue *addr = ld->operand_count == 1 ? ld->operands[0] : NULL;
            ir_remove(ld);
            if (addr && addr->def && addr->def->op == IR_GLOBAL_ADDR_OP && addr->uses == 0)
                ir_remove(addr->def);
        }
    }
    return changed;
}

typedef struct {
    IrValue *slot;
    IrInst *store, *destroy, *dealloc;
} OptionalArg;

/* A private argument is initialized once, passed by borrowing, then
 * destroyed and deallocated. No alias or observation may escape. */
static bool optional_args(IrInst *call, IrInst *test, OptionalArg args[2]) {
    unsigned remaining = 2;
    for (unsigned k = 0; k != 2; ++k) {
        IrValue *v = call->operands[k + 1];
        if (!v->is_addr || !v->def || v->def->block != test->block || v->def->op != IR_ALLOC_STACK_OP ||
            v->def->at.decl || v->uses != 4) return false;
        args[k].slot = v;
    }
    if (args[0].slot == args[1].slot || args[0].slot->ty != args[1].slot->ty) return false;
    for (IrInst *i = call->prev; i && remaining; i = i->prev) {
        if (i->op == IR_FUNCTION_REF_OP || i->op == IR_METATYPE_OP ||
            i->op == IR_ENUM_OP || i->op == IR_COPY_VALUE_OP) continue;
        if (i->op == IR_ALLOC_STACK_OP) {
            if (i != args[0].slot->def && i != args[1].slot->def) return false;
            --remaining;
            continue;
        }
        if (i->op != IR_STORE_OP || !(i->at.flags & IR_F_INIT)) return false;
        unsigned k = i->operands[1] == args[1].slot;
        if (args[k].store || i->operands[1] != args[k].slot) return false;
        args[k].store = i;
    }
    if (remaining || !args[0].store || !args[1].store) return false;
    for (IrInst *i = call->next; i != test; i = i->next) {
        if (i == test->operands[0]->def) continue;
        if (i->op != IR_DESTROY_ADDR_OP && i->op != IR_DEALLOC_STACK_OP) return false;
        unsigned k = i->operands[0] == args[1].slot;
        if (i->operands[0] != args[k].slot) return false;
        if (i->op == IR_DESTROY_ADDR_OP) args[k].destroy = i;
        else args[k].dealloc = i;
    }
    return args[0].destroy && args[1].destroy && args[0].dealloc && args[1].dealloc;
}

/* Comparing an optional to none cannot invoke payload equality. If the
 * present arm immediately unwraps a second copy, switch once on the
 * comparison copy and forward the owned payload through that arm. */
static bool fold_optional_test(IrModule *m, IrFunc *f, IrInst *test) {
    if (!test || test->op != IR_COND_BR_OP || test->at.number != IR_OPEN ||
        test->at.succs[1].count || test->operands[0]->uses != 1) return false;
    IrInst *bit = test->operands[0]->def;
    if (!bit || bit->op != IR_STRUCT_EXTRACT_OP || bit->block != test->block ||
        bit->operands[0]->uses != 1 || !is_i1_ty(bit->results[0]->ty)) return false;
    IrInst *call = bit->operands[0]->def;
    if (!call || call->op != IR_APPLY_OP || call->block != test->block ||
        call->operand_count != 4 || call->result_count != 1 || (call->at.flags & (IR_F_THROWS | IR_F_AWAIT)))
        return false;
    IrInst *ref = call->operands[0]->def;
    const IrFunc *fn = ref && ref->op == IR_FUNCTION_REF_OP ? ref->at.func : NULL;
    const Dcl *d = fn ? fn->decl : NULL;
    if (!d || d->kind != DCL_FUNC || !fn->is_declaration || fn->is_dynamic_replaceable ||
        !sv_eq_cstr(d->name, "==") || !fn->sig || fn->sig->param_count != 3 ||
        fn->sig->params[2].conv != IR_IN_TRIVIAL || call->operands[3]->own != IR_NONE ||
        fn->sig->params[0].conv != IR_INDIRECT_IN_GUARANTEED ||
        fn->sig->params[1].conv != IR_INDIRECT_IN_GUARANTEED) return false;
    const Ty *opt = call->operands[1]->ty;
    if (!ty_is(opt, TY_NOMINAL) || opt->as.nominal.arg_count != 1 ||
        !dcl_is_known(m->cx, ty_decl(opt), DCL_K_OPTIONAL) ||
        dcl_nominal(m->cx, d) != ty_decl(opt) || dcl_module_of(d) != dcl_module_of(ty_decl(opt))) return false;
    const Dcl *field = NULL;
    uint32_t bits;
    if (!is_single_field_int_ty(m->cx, bit->operands[0]->ty, &bits, NULL, &field) ||
        bits != 1 || !field || bit->at.decl != field) return false;
    OptionalArg args[2] = {0};
    if (!optional_args(call, test, args)) return false;
    IrInst *x = args[0].store->operands[0]->def, *y = args[1].store->operands[0]->def;
    if (!x || !y) return false;
    IrInst *nil = x->op == IR_ENUM_OP ? x : y;
    IrInst *copy = nil == y ? x : y;
    if (nil->op != IR_ENUM_OP || nil->operand_count || !nil->at.decl ||
        nil->block != test->block || !sv_eq_cstr(nil->at.decl->name, "none") || nil->results[0]->uses != 1 ||
        copy->op != IR_COPY_VALUE_OP || copy->results[0]->uses != 1 || copy->block != test->block ||
        copy->operands[0]->own != IR_OWNED || copy->operands[0]->ty != opt) return false;
    IrSucc empty = test->at.succs[0];
    IrBlock *unwrap = test->at.succs[1].block;
    if (unwrap == test->block || unwrap == empty.block || unwrap->params.count ||
        unwrap->preds.count != 1 || unwrap->preds.items[0] != test->block) return false;
    IrInst *sw = unwrap->last;
    if (!sw || sw->op != IR_SWITCH_ENUM_OP || sw->at.case_count != 2 || sw->at.succ_count != 2 ||
        sw->operands[0]->uses != 1 || !sw->prev || sw->prev->op != IR_COPY_VALUE_OP ||
        sw->operands[0]->def != sw->prev || sw->prev->operands[0] != copy->operands[0]) return false;
    IrInst *again = sw->prev;
    for (IrInst *i = unwrap->first; i != again; i = i->next) {
        if (i->op == IR_BEGIN_ACCESS_OP && i->at.number == IR_ACCESS_READ) continue;
        if (i->op == IR_END_ACCESS_OP) continue;
        if (i->op == IR_LOAD_OP && (i->at.flags & (IR_F_TRIVIAL | IR_F_COPY))) continue;
        return false;
    }
    unsigned present = sw->at.cases[0].decl == nil->at.decl;
    const Dcl *some = sw->at.cases[present].decl;
    if (sw->at.cases[!present].decl != nil->at.decl || !some || !sv_eq_cstr(some->name, "some")) return false;
    IrBlock *body = sw->at.succs[present].block;
    if (body->params.count != 1 || body->params.items[0]->own != IR_OWNED ||
        body->params.items[0]->ty != opt->as.nominal.args[0]) return false;

    IrB b = {.m = m, .f = f, .block = test->block, .loc = test->loc, .scope = test->scope};
    IrBlock *absent = empty.block;
    if (empty.count) {
        absent = irb_block(&b);
        irb_at(&b, absent);
        irb_br(&b, empty.block, test->operands + empty.first, empty.count);
        irb_at(&b, test->block);
    }
    IrValue *payload = irb_param(&b, unwrap, opt->as.nominal.args[0], false, IR_OWNED);
    IrCase cases[] = {{.decl = some}, {.decl = nil->at.decl}};
    ir_remove(test);
    irb_switch_enum(&b, copy->results[0], cases, (IrBlock *[]){unwrap, absent}, 2);
    replace_term_with_br(f, sw, body, &payload, 1);
    ir_remove(again);
    ir_remove(bit);
    ir_remove(call);
    for (unsigned k = 0; k != 2; ++k) {
        ir_remove(args[k].dealloc);
        ir_remove(args[k].destroy);
        ir_remove(args[k].store);
        ir_remove(args[k].slot->def);
    }
    ir_remove(nil);
    return true;
}

static const IrFunc *dictionary_method(OneCx *cx, IrInst *ref) {
    const IrFunc *fn = ref && ref->op == IR_FUNCTION_REF_OP ? ref->at.func : NULL;
    if (!fn || !fn->decl || !fn->is_declaration || fn->is_dynamic_replaceable || !fn->sig ||
        fn->sig->rep != IR_REP_METHOD || fn->sig->async || fn->sig->error ||
        fn->sig->coro != IR_CORO_NONE || fn->sig->param_count != 2 ||
        fn->sig->params[1].conv != IR_IN_GUARANTEED) return NULL;
    const Dcl *dict = dcl_nominal(cx, fn->decl);
    return dcl_is_known(cx, dict, DCL_K_DICTIONARY) &&
           dcl_module_of(fn->decl) == dcl_module_of(dict) ? fn : NULL;
}

/* The key subscript has the same parameters as index(forKey:), but
 * returns an indirect optional of the second generic parameter. Use
 * only the exported getter of the defining module. */
static IrFunc *dictionary_key_getter(IrModule *m, const IrSig *lookup, const Dcl *optional) {
    const Ty *self = lookup->params[1].ty;
    if (!ty_is(self, TY_NOMINAL) || self->as.nominal.arg_count != 2 ||
        !dcl_is_known(m->cx, ty_decl(self), DCL_K_DICTIONARY) ||
        self->as.nominal.args[0] != lookup->params[0].ty) return NULL;
    const Dcl *dict = ty_decl(self);
    DclList members;
    if (!dcl_lookup(m->cx, dict, sv_from_cstr("subscript"), &members)) return NULL;
    const Dcl *sub = NULL;
    for (uint32_t k = 0; k < members.count; ++k) {
        const Dcl *d = members.items[k];
        const DclParam *ps;
        uint32_t n;
        if (d->kind != DCL_SUBSCRIPT || dcl_module_of(d) != dcl_module_of(dict) ||
            !dcl_params(m->cx, d, &ps, &n) || n != 1 || ps[0].label.len ||
            ps[0].type != lookup->params[0].ty) continue;
        if (sub) return NULL;
        sub = d;
    }
    const Dcl *get = sub ? dcl_accessor(m->cx, sub, DCL_GET) : NULL;
    const char *name = get ? dcl_image_symbol(m->cx, get, SDK_SYM_ENTITY) : NULL;
    if (!name) return NULL;
    IrSig proto = *lookup;
    IrSlotTy out = {.ty = ty_nominal(m->cx, optional, self->as.nominal.args + 1, 1),
                    .conv = IR_INDIRECT_OUT};
    proto.results = &out;
    const IrSig *sig = ir_sig(m->cx, &proto);
    IrFunc *fn = ir_find_func(m, name);
    if (!fn) return ir_func(m, name, IR_EXTERNAL, sig, get);
    return fn->sig == sig && fn->is_declaration && !fn->is_dynamic_replaceable ? fn : NULL;
}

/* An index used only to get the value of the same key need not escape
 * the lookup. Forward the optional value to the original join. Keep
 * arbitrary hashing callbacks, intervening writes, and dynamic accesses
 * out of the rewrite. */
static bool fold_index_lookup(IrModule *m, IrFunc *f, IrInst *sw) {
    if (!sw || sw->op != IR_SWITCH_ENUM_OP || sw->operand_count != 1 ||
        sw->at.succ_count != 2 || sw->at.case_count != 2 || sw->operands[0]->uses != 1)
        return false;
    IrInst *copy = sw->operands[0]->def;
    if (!copy || copy->op != IR_COPY_VALUE_OP || copy->block != sw->block) return false;
    for (IrInst *i = copy->next; i != sw; i = i->next)
        if (i->op != IR_FUNCTION_REF_OP && i->op != IR_METATYPE_OP) return false;
    IrValue *index = copy->operands[0];
    IrInst *find = index->def;
    if (index->uses != 2 || !find || find->op != IR_APPLY_OP || find->block != sw->block ||
        find->operand_count != 3 || find->result_count != 1 || !find->at.subs ||
        (find->at.flags & (IR_F_THROWS | IR_F_AWAIT)) ||
        !find->at.subs->types || !find->at.subs->sig || find->at.subs->sig->param_count != 2 ||
        !ty_is(index->ty, TY_NOMINAL) || !dcl_is_known(m->cx, ty_decl(index->ty), DCL_K_OPTIONAL))
        return false;
    const IrFunc *lookup = dictionary_method(m->cx, find->operands[0]->def);
    const DclParam *ps;
    uint32_t n;
    if (!lookup || lookup->decl->kind != DCL_FUNC || !sv_eq_cstr(lookup->decl->name, "index") ||
        lookup->sig->result_count != 1 || lookup->sig->results[0].conv != IR_OUT_OWNED ||
        lookup->sig->params[0].conv != IR_INDIRECT_IN_GUARANTEED ||
        !dcl_params(m->cx, lookup->decl, &ps, &n) || n != 1 || !sv_eq_cstr(ps[0].label, "forKey") ||
        ps[0].type != lookup->sig->params[0].ty) return false;
    const Ty *key = find->at.subs->types[0], *value = find->at.subs->types[1];
    if (!is_swift_std_int_or_bool_ty(m->cx, key, NULL, NULL, NULL) ||
        !is_swift_std_int_or_bool_ty(m->cx, value, NULL, NULL, NULL)) return false;
    IrValue *self = find->operands[2], *arg = find->operands[1];
    IrInst *load = self->def;
    if (!load || load->op != IR_LOAD_OP || !(load->at.flags & IR_F_COPY) ||
        load->block != sw->block || self->own != IR_OWNED || self->uses != 2 ||
        !arg->def || arg->def->op != IR_ALLOC_STACK_OP || arg->ty != key ||
        find->next->op != IR_DESTROY_VALUE_OP || find->next->operands[0] != self ||
        find->next->next->op != IR_DEALLOC_STACK_OP || find->next->next->operands[0] != arg ||
        find->next->next->next != copy) return false;
    IrValue *address = load->operands[0];
    IrInst *p = load->next;
    IrInst *end_read = NULL;
    if (address->def && address->def->op == IR_BEGIN_ACCESS_OP) {
        if (address->def->at.number != IR_ACCESS_READ || address->def->at.flags & IR_F_DYNAMIC ||
            address->uses != 2 || p->op != IR_END_ACCESS_OP || p->operands[0] != address) return false;
        end_read = p;
        address = address->def->operands[0];
        p = p->next;
    }
    if (!address->def || address->def->op != IR_ALLOC_STACK_OP) return false;
    for (; p != find; p = p->next)
        if (p != arg->def && p != find->operands[0]->def &&
            !(p->op == IR_STORE_OP && p->operands[1] == arg && (p->at.flags & IR_F_TRIVIAL)))
            return false;

    if (!sw->at.cases[0].decl || !sw->at.cases[1].decl) return false;
    unsigned hit = sv_eq_cstr(sw->at.cases[1].decl->name, "some");
    if (!sv_eq_cstr(sw->at.cases[hit].decl->name, "some") ||
        !sv_eq_cstr(sw->at.cases[!hit].decl->name, "none")) return false;
    IrBlock *body = sw->at.succs[hit].block, *miss = sw->at.succs[!hit].block;
    if (body == miss || body == sw->block || body->params.count != 1 ||
        body->preds.count != 1 || body->preds.items[0] != sw->block) return false;
    IrValue *idx = body->params.items[0];
    p = body->first;
    IrInst *access = NULL;
    if (p->op == IR_BEGIN_ACCESS_OP) {
        if (p->at.number != IR_ACCESS_READ || p->at.flags & IR_F_DYNAMIC ||
            p->operands[0] != address || p->results[0]->uses != 2) return false;
        access = p;
        p = p->next;
    }
    if (p->op != IR_LOAD_OP || !(p->at.flags & IR_F_COPY) || p->results[0]->uses != 2 ||
        p->operands[0] != (access ? access->results[0] : address)) return false;
    IrValue *again = p->results[0];
    p = p->next;
    if (access) {
        if (p->op != IR_END_ACCESS_OP || p->operands[0]->def != access) return false;
        p = p->next;
    }
    const IrFunc *read = dictionary_method(m->cx, p);
    const Ty *ret = lookup->sig->results[0].ty;
    if (!read || read->decl->kind != DCL_ACCESSOR || read->decl->acc != DCL_GET ||
        !read->decl->parent || read->decl->parent->kind != DCL_SUBSCRIPT ||
        !ty_is(ret, TY_NOMINAL) || ty_decl(ret) != ty_decl(index->ty) || ret->as.nominal.arg_count != 1 ||
        read->sig->params[0].ty != ret->as.nominal.args[0] ||
        !dcl_params(m->cx, read->decl->parent, &ps, &n) || n != 1 || ps[0].label.len ||
        ps[0].type != read->sig->params[0].ty ||
        read->sig->result_count != 2 || read->sig->params[1].ty != lookup->sig->params[1].ty ||
        read->sig->params[0].conv != IR_IN_GUARANTEED ||
        read->sig->results[0].conv != IR_INDIRECT_OUT || read->sig->results[1].conv != IR_INDIRECT_OUT ||
        p->results[0]->uses != 1 || p->next->op != IR_ALLOC_STACK_OP ||
        p->next->next->op != IR_ALLOC_STACK_OP) return false;
    IrValue *a = p->next->results[0], *b = p->next->next->results[0];
    IrInst *get = p->next->next->next;
    if (a->ty != key || b->ty != value || a->uses != 3 || b->uses != 3 ||
        get->op != IR_APPLY_OP || get->result_count || get->operand_count != 5 ||
        (get->at.flags & (IR_F_THROWS | IR_F_AWAIT)) || get->at.subs != find->at.subs ||
        get->operands[0]->def != p || get->operands[1] != a || get->operands[2] != b ||
        get->operands[3] != idx || get->operands[4] != again || idx->uses != 2) return false;
    p = get->next;
    if (p->op != IR_LOAD_OP || !(p->at.flags & IR_F_TRIVIAL) || p->operands[0] != a || p->results[0]->uses ||
        p->next->op != IR_LOAD_OP || !(p->next->at.flags & IR_F_TRIVIAL) || p->next->operands[0] != b ||
        p->next->results[0]->uses != 1) return false;
    IrValue *result = p->next->results[0];
    p = p->next->next;
    IrValue *cleanup[] = {b, a, idx, again};
    for (unsigned j = 0; j < 4; ++j, p = p->next)
        if (p->op != (j < 2 ? IR_DEALLOC_STACK_OP : IR_DESTROY_VALUE_OP) ||
            p->operands[0] != cleanup[j]) return false;
    if (p->op != IR_BR_OP || p->operand_count != 1 || p->operands[0] != result ||
        result->own != IR_NONE) return false;
    IrBlock *join = p->at.succs[0].block;
    IrInst *drop = NULL;
    for (uint32_t j = 0; j < f->blocks.count && !drop; ++j)
        for (IrInst *i = f->blocks.items[j]->first; i; i = i->next)
            if (i->op == IR_DESTROY_VALUE_OP && i->operands[0] == index) { drop = i; break; }
    if (!drop) return false;

    const Dcl *optional = ty_decl(index->ty);
    IrFunc *fn = dictionary_key_getter(m, lookup->sig, optional);
    if (!fn) return false;
    const Ty *opt = ty_nominal(m->cx, optional, &value, 1);
    IrValue *tmp = ir_insert_before(find, IR_ALLOC_STACK_OP, NULL, 0,
                                    &(IrAttrs){.ty = opt}, NULL, 0)->results[0];
    IrValue *ref = ir_insert_before(find, IR_FUNCTION_REF_OP, NULL, 0,
                                    &(IrAttrs){.func = fn}, NULL, 0)->results[0];
    /* The key setup above touches only its own trivial temporary. Keep
     * the static read open for the getter and borrow the local directly. */
    IrValue *borrow = ir_insert_before(load, IR_LOAD_BORROW_OP, load->operands, 1, NULL, NULL, 0)->results[0];
    IrValue *args[] = {ref, tmp, arg, borrow};
    ir_insert_before(find, IR_APPLY_OP, args, 4, &(IrAttrs){.subs = find->at.subs}, NULL, 0);
    ir_insert_before(find, IR_END_BORROW_OP, &borrow, 1, NULL, NULL, 0);
    if (end_read) {
        ir_insert_before(find, IR_END_ACCESS_OP, end_read->operands, 1, &end_read->at, NULL, 0);
        ir_remove(end_read);
    }
    IrValue *got = ir_insert_before(find, IR_LOAD_OP, &tmp, 1,
                                    &(IrAttrs){.flags = IR_F_TRIVIAL}, NULL, 0)->results[0];
    ir_insert_before(find, IR_DEALLOC_STACK_OP, &tmp, 1, NULL, NULL, 0);
    IrB build = {.m = m, .f = f, .block = sw->block, .loc = sw->loc, .scope = sw->scope};
    IrCase cases[] = {sw->at.cases[hit], sw->at.cases[!hit]};
    ir_remove(sw);
    irb_switch_enum(&build, got, cases, (IrBlock *[]){join, miss}, 2);
    ir_remove(drop);
    ir_remove(copy);
    ir_remove(find->next);
    ir_remove(find);
    ir_remove(load);
    return true;
}

/* Flipping a branch can leave its old negation between a predicate and
 * the branch. Drop the dead pair before inspecting the predicate's uses. */
static bool drop_dead_negation(IrInst *term) {
    if (!term || term->op != IR_COND_BR_OP) return false;
    IrValue *bit = term->operands[0];
    if (bit->uses != 2 || !bit->def || bit->def->block != term->block || !is_i1_ty(bit->ty))
        return false;
    IrInst *lit = bit->def->next;
    if (lit->op != IR_INTEGER_LITERAL_OP || lit->results[0]->uses != 1) return false;
    IrInst *inv = lit->next;
    if (inv->op != IR_BUILTIN_OP || inv->operand_count != 2 || inv->result_count != 1 ||
        inv->results[0]->uses || !sv_eq_cstr(inv->at.text, "xor_Int1") ||
        inv->operands[0] != bit || inv->operands[1] != lit->results[0]) return false;
    ir_remove(inv);
    ir_remove(lit);
    return true;
}

static bool cfg_optional_tests(IrModule *m, IrFunc *f, Arena *arena) {
    if (m->cx->options && m->cx->options->debug_variables) return false;
    bool changed = false;
    for (uint32_t k = 0; k < f->blocks.count; ++k) {
        IrInst *term = f->blocks.items[k]->last;
        if (drop_dead_negation(term)) changed = true;
        if (!fold_optional_test(m, f, term) && !fold_index_lookup(m, f, term)) continue;
        ir_preds(f);
        changed = true;
    }
    if (changed) ir_opt_cfg_remove_unreachable(f, arena);
    return changed;
}

static bool cfg_lower_equatable_match(IrModule *m, IrFunc *f, Arena *arena) {
    if (!m || !f || f->is_declaration || f->refused || !f->blocks.count) return false;
    bool changed = false;
    ReplList rl = {0};
    ONE_VEC(IrInst *) dead = {0};

    for (uint32_t b = 0; b < f->blocks.count; b++) {
        for (IrInst *i = f->blocks.items[b]->first; i; i = i->next) {
            if (i->op != IR_APPLY_OP || i->operand_count != 3 || i->result_count != 1)
                continue;
            if (i->at.flags & IR_F_THROWS) continue;
            const IrValue *callee = i->operands[0];
            if (!callee || !callee->def || callee->def->op != IR_FUNCTION_REF_OP ||
                !callee->def->at.func || !callee->def->at.func->symbol)
                continue;
            /* Swift stdlib generic Equatable.~= operator: func ~= <T: Equatable>(T, T) -> Bool */
            if (strcmp(callee->def->at.func->symbol, "$ss2teoiySbx_xtSQRzlF") != 0)
                continue;
            if (!i->at.subs || !i->at.subs->sig || i->at.subs->sig->param_count != 1 ||
                !i->at.subs->types)
                continue;
            const Ty *arg_ty = i->at.subs->types[0];
            uint32_t bits = 0;
            const Ty *builtin_ty = NULL;
            const Dcl *val_field = NULL;
            if (!is_swift_std_int_or_bool_ty(m->cx, arg_ty, &bits, &builtin_ty, &val_field) ||
                !val_field)
                continue;
            const Ty *res_ty = i->results[0]->ty;
            uint32_t rbits = 0;
            const Ty *rbuiltin_ty = NULL;
            const Dcl *bool_field = NULL;
            if (!is_swift_bool_ty(res_ty) ||
                !is_single_field_int_ty(m->cx, res_ty, &rbits, &rbuiltin_ty, &bool_field) ||
                rbits != 1u || !rbuiltin_ty || !bool_field)
                continue;
            IrValue *lhs_addr = i->operands[1];
            IrValue *rhs_addr = i->operands[2];
            if (!lhs_addr->is_addr || !rhs_addr->is_addr ||
                lhs_addr->ty != arg_ty || rhs_addr->ty != arg_ty ||
                lhs_addr->own != IR_NONE || rhs_addr->own != IR_NONE)
                continue;

            IrInst *ld_l = ir_insert_before(i, IR_LOAD_OP, &lhs_addr, 1,
                                            &(IrAttrs){.flags = IR_F_TRIVIAL}, NULL, 0);
            IrInst *ld_r = ir_insert_before(i, IR_LOAD_OP, &rhs_addr, 1,
                                            &(IrAttrs){.flags = IR_F_TRIVIAL}, NULL, 0);
            if (!ld_l || !ld_r || ld_l->result_count != 1 || ld_r->result_count != 1) continue;
            IrInst *ex_l = ir_insert_before(i, IR_STRUCT_EXTRACT_OP, &ld_l->results[0], 1,
                                            &(IrAttrs){.decl = val_field}, NULL, 0);
            IrInst *ex_r = ir_insert_before(i, IR_STRUCT_EXTRACT_OP, &ld_r->results[0], 1,
                                            &(IrAttrs){.decl = val_field}, NULL, 0);
            if (!ex_l || !ex_r || ex_l->result_count != 1 || ex_r->result_count != 1) continue;
            char cmp_name[24];
            snprintf(cmp_name, sizeof cmp_name, "cmp_eq_Int%u", bits);
            IrValue *eq = emit_builtin_2(f, i, cmp_name, ex_l->results[0], ex_r->results[0],
                                         rbuiltin_ty);
            if (!eq) continue;
            IrInst *bwrap = ir_insert_before(i, IR_STRUCT_OP, &eq, 1,
                                             &(IrAttrs){.ty = res_ty}, NULL, 0);
            if (!bwrap || bwrap->result_count != 1) continue;
            repl_add(arena, &rl, i->results[0], bwrap->results[0]);
            *ONE_PUSH(arena, &dead) = i;
            changed = true;
        }
    }
    if (changed) {
        (void)repl_apply(f, arena, &rl);
        for (uint32_t k = 0; k < dead.count; k++) {
            IrInst *ap = dead.items[k];
            IrValue *fn_ref = ap->operand_count >= 1 ? ap->operands[0] : NULL;
            ir_remove(ap);
            if (fn_ref && fn_ref->def && fn_ref->def->op == IR_FUNCTION_REF_OP &&
                fn_ref->uses == 0)
                ir_remove(fn_ref->def);
        }
    }
    return changed;
}

typedef struct DiscKey {
    IrValue *base;
    const Dcl *field;
} DiscKey;

static bool extract_disc_cmp(const IrInst *term, DiscKey *disc_out, IrValue **raw_disc_out,
                             uint64_t *val_out, uint32_t *bits_out,
                             IrBlock **match_out, IrBlock **miss_out) {
    if (!term || term->op != IR_COND_BR_OP || term->at.succ_count != 2) return false;
    if (term->at.succs[0].count != 0 || term->at.succs[1].count != 0) return false;
    const IrValue *cond = strip_trivial_struct_wrap(term->operands[0]);
    if (!cond || !cond->def || cond->def->op != IR_BUILTIN_OP || cond->def->operand_count != 2)
        return false;
    StrView pred;
    uint32_t bits = 0;
    if (!parse_cmp_pred(cond->def->at.text, &pred, &bits)) return false;
    if (bits != 8u && bits != 16u && bits != 32u && bits != 64u) return false;
    bool is_eq = sv_eq_cstr(pred, "eq");
    bool is_ne = sv_eq_cstr(pred, "ne");
    if (!is_eq && !is_ne) return false;

    IrValue *op0 = cond->def->operands[0];
    IrValue *op1 = cond->def->operands[1];
    uint64_t cval = 0;
    uint32_t cbits = 0;
    IrValue *disc_v = NULL;
    if (get_const_int_unwrapped(op1, &cval, &cbits) && cbits == bits &&
        !get_const_int_unwrapped(op0, NULL, NULL)) {
        disc_v = op0;
    } else if (get_const_int_unwrapped(op0, &cval, &cbits) && cbits == bits &&
               !get_const_int_unwrapped(op1, NULL, NULL)) {
        disc_v = op1;
    } else {
        return false;
    }

    disc_v = (IrValue *)strip_trivial_struct_wrap(disc_v);
    if (disc_v->is_addr || disc_v->own != IR_NONE) return false;
    uint32_t dbits = 0;
    if (!scalar_int_bits(disc_v->ty, &dbits) || dbits != bits) return false;

    if (disc_v->def && disc_v->def->op == IR_STRUCT_EXTRACT_OP &&
        disc_v->def->operand_count == 1 && disc_v->def->at.decl) {
        disc_out->base = disc_v->def->operands[0];
        disc_out->field = disc_v->def->at.decl;
    } else {
        disc_out->base = disc_v;
        disc_out->field = NULL;
    }
    *raw_disc_out = disc_v;
    *val_out = cval & width_mask(bits);
    *bits_out = bits;
    *match_out = is_eq ? term->at.succs[0].block : term->at.succs[1].block;
    *miss_out = is_eq ? term->at.succs[1].block : term->at.succs[0].block;
    return (*match_out != NULL && *miss_out != NULL && *match_out != *miss_out);
}

static bool block_insts_are_local_pure(const IrBlock *bb) {
    if (!bb || !bb->last) return false;
    for (const IrInst *i = bb->first; i && i != bb->last; i = i->next) {
        if (i->op == IR_GLOBAL_ADDR_OP && i->result_count == 1 && i->results[0]->uses == 0)
            continue;
        if (i->op == IR_FUNCTION_REF_OP && i->result_count == 1 && i->results[0]->uses == 0)
            continue;
        if (i->op == IR_DEBUG_VALUE_OP)
            continue;
        if (!is_pure_no_trap_inst(i)) return false;
        for (uint32_t r = 0; r < i->result_count; r++) {
            const IrValue *rv = i->results[r];
            uint32_t local_uses = 0;
            for (const IrInst *u = i->next; u; u = u->next) {
                for (uint32_t n = 0; n < u->operand_count; n++) {
                    if (u->operands[n] == rv) local_uses++;
                }
            }
            if (local_uses != rv->uses) return false;
        }
    }
    return true;
}

typedef struct SwChainCase {
    uint64_t val;
    IrBlock *target;
} SwChainCase;

bool ir_opt_cfg_fold_switches(IrModule *m, IrFunc *f, Arena *arena) {
    (void)m;
    if (!f || f->is_declaration || f->refused || f->blocks.count < 5) return false;
    bool changed = false;

    for (uint32_t iter = 0; iter < 8u; iter++) {
        ir_preds(f);
        bool *pinned_block = build_pinned_blocks(f, arena);
        IrDom *dom = ir_dom(f, arena);
        bool round = false;

        for (uint32_t b = 0; b < f->blocks.count; b++) {
            IrBlock *hdr = f->blocks.items[b];
            if (!hdr || !hdr->last || hdr->last->op != IR_COND_BR_OP) continue;

            DiscKey disc = {0};
            IrValue *raw_disc = NULL;
            uint64_t c0 = 0;
            uint32_t bits = 0;
            IrBlock *m0 = NULL, *cur = NULL;
            if (!extract_disc_cmp(hdr->last, &disc, &raw_disc, &c0, &bits, &m0, &cur))
                continue;
            if (!value_dominates(dom, raw_disc, hdr->last)) continue;

            ONE_VEC(SwChainCase) cases = {0};
            ONE_VEC(IrBlock *) chain_blks = {0};
            ONE_VEC(uint64_t) seen = {0};
            *ONE_PUSH(arena, &cases) = (SwChainCase){.val = c0, .target = m0};
            *ONE_PUSH(arena, &seen) = c0;
            *ONE_PUSH(arena, &chain_blks) = hdr;

            IrBlock *prev = hdr;
            while (chain_blks.count < 512u && cur && cur != hdr && cur->id < f->block_count &&
                   !pinned_block[cur->id] && cur->params.count == 0 &&
                   cur->preds.count == 1 && cur->preds.items[0] == prev) {
                bool dup_blk = false;
                for (uint32_t k = 0; k < chain_blks.count; k++) {
                    if (chain_blks.items[k] == cur) { dup_blk = true; break; }
                }
                if (dup_blk || !block_insts_are_local_pure(cur)) break;
                DiscKey disc_k = {0};
                IrValue *raw_k = NULL;
                uint64_t ck = 0;
                uint32_t bits_k = 0;
                IrBlock *mk = NULL, *miss_k = NULL;
                if (!extract_disc_cmp(cur->last, &disc_k, &raw_k, &ck, &bits_k, &mk, &miss_k))
                    break;
                if (bits_k != bits || disc_k.base != disc.base || disc_k.field != disc.field)
                    break;
                if (mk == cur) break;
                bool dup_val = false;
                for (uint32_t k = 0; k < seen.count; k++) {
                    if (seen.items[k] == ck) { dup_val = true; break; }
                }
                if (!dup_val) {
                    *ONE_PUSH(arena, &seen) = ck;
                    *ONE_PUSH(arena, &cases) = (SwChainCase){.val = ck, .target = mk};
                }
                *ONE_PUSH(arena, &chain_blks) = cur;
                prev = cur;
                cur = miss_k;
            }

            if (chain_blks.count < 4u || cases.count < 4u || !cur) continue;
            /* Ensure default target and case targets aren't swallowed chain blocks. */
            bool bad_target = false;
            for (uint32_t k = 1; k < chain_blks.count && !bad_target; k++) {
                if (chain_blks.items[k] == cur) bad_target = true;
                for (uint32_t c = 0; c < cases.count && !bad_target; c++) {
                    if (chain_blks.items[k] == cases.items[c].target) bad_target = true;
                }
            }
            if (bad_target) continue;

            Arena *perma = f->module->cx->arena;
            uint32_t total = cases.count + 1u;
            IrCase *ir_cases = ONE_NEW_N(perma, IrCase, total);
            IrSucc *ir_succs = ONE_NEW_N(perma, IrSucc, total);
            for (uint32_t c = 0; c < cases.count; c++) {
                ir_cases[c] = (IrCase){.number = cases.items[c].val, .is_default = false};
                ir_succs[c] = (IrSucc){.block = cases.items[c].target, .first = 1u, .count = 0u};
            }
            ir_cases[cases.count] = (IrCase){.is_default = true};
            ir_succs[cases.count] = (IrSucc){.block = cur, .first = 1u, .count = 0u};

            IrInst *old_term = hdr->last;
            SrcLoc loc = old_term->loc;
            const IrScope *scope = old_term->scope;
            IrAttrs at = {
                .cases = ir_cases, .case_count = total,
                .succs = ir_succs, .succ_count = total,
            };
            ir_remove(old_term);
            IrB ib = {.m = f->module, .f = f, .block = hdr, .loc = loc, .scope = scope};
            (void)irb_inst(&ib, IR_SWITCH_VALUE_OP, &raw_disc, 1u, &at, NULL, 0u);
            ir_preds(f);
            ir_opt_cfg_remove_unreachable(f, arena);
            round = true;
            changed = true;
            break;
        }
        if (!round) break;
    }
    return changed;
}

/* =========================================================================
 * Pass 7: Single-block Exclusivity Access Coalescing & Forwarding
 * ========================================================================= */

static bool scan_simple_access_span(IrInst *begin_inst, IrInst **end_out,
                                    IrValue **last_val_out, bool *has_store_out,
                                    bool *only_loads_out) {
    if (!begin_inst || begin_inst->op != IR_BEGIN_ACCESS_OP ||
        begin_inst->operand_count != 1 || begin_inst->result_count != 1)
        return false;
    IrAccess kind = (IrAccess)begin_inst->at.number;
    if (kind != IR_ACCESS_READ && kind != IR_ACCESS_MODIFY) return false;
    IrValue *acc = begin_inst->results[0];
    if (!acc || !acc->is_addr || acc->own != IR_NONE) return false;

    uint32_t local_uses = 0;
    IrInst *end_inst = NULL;
    IrValue *last_val = NULL;
    bool has_store = false;
    bool only_loads = true;

    for (IrInst *cur = begin_inst->next; cur; cur = cur->next) {
        if (cur->op == IR_END_ACCESS_OP && cur->operand_count == 1 &&
            cur->operands[0] == acc) {
            local_uses++;
            end_inst = cur;
            break;
        }
        if (cur->op == IR_DEBUG_VALUE_OP) {
            for (uint32_t n = 0; n < cur->operand_count; n++)
                if (cur->operands[n] == acc) local_uses++;
            continue;
        }
        if (is_trivial_load(cur) && cur->operands[0] == acc) {
            local_uses++;
            last_val = cur->results[0];
            continue;
        }
        if (is_trivial_store(cur) && cur->operands[1] == acc) {
            if (cur->operands[0] == acc) return false;
            local_uses++;
            last_val = cur->operands[0];
            has_store = true;
            only_loads = false;
            continue;
        }
        if (!is_pure_no_trap_inst(cur)) return false;
        /* Pure ops must not escape or reference the access handle. */
        for (uint32_t n = 0; n < cur->operand_count; n++)
            if (cur->operands[n] == acc) return false;
        only_loads = false;
    }

    if (!end_inst || local_uses != acc->uses) return false;
    *end_out = end_inst;
    if (last_val_out) *last_val_out = last_val;
    if (has_store_out) *has_store_out = has_store;
    if (only_loads_out) *only_loads_out = only_loads;
    return true;
}

static bool cfg_coalesce_accesses(IrModule *m, IrFunc *f, Arena *arena) {
    (void)m;
    if (!f || f->is_declaration || f->refused || !f->blocks.count) return false;
    bool changed = false;

    for (uint32_t b = 0; b < f->blocks.count; b++) {
        IrBlock *bb = f->blocks.items[b];
        for (uint32_t step = 0; step < 32u; step++) {
            bool round = false;
            for (IrInst *a1 = bb->first; a1; a1 = a1->next) {
                if (a1->op != IR_BEGIN_ACCESS_OP) continue;
                IrInst *e1 = NULL;
                IrValue *val1 = NULL;
                bool store1 = false, only_loads1 = false;
                if (!scan_simple_access_span(a1, &e1, &val1, &store1, &only_loads1))
                    continue;
                /* First, fold any load immediately following a store inside a1. */
                if (store1) {
                    IrValue *cur_val = NULL;
                    ReplList rl = {0};
                    InstVec dead = {0};
                    IrValue *acc1 = a1->results[0];
                    for (IrInst *cur = a1->next; cur && cur != e1; cur = cur->next) {
                        if (is_trivial_store(cur) && cur->operands[1] == acc1) {
                            cur_val = cur->operands[0];
                        } else if (is_trivial_load(cur) && cur->operands[0] == acc1 &&
                                   cur_val && cur_val->ty == cur->results[0]->ty &&
                                   cur_val->own == IR_NONE && !cur_val->is_addr) {
                            repl_add(arena, &rl, cur->results[0], cur_val);
                            *ONE_PUSH(arena, &dead) = cur;
                        }
                    }
                    if (rl.old_v.count) {
                        (void)repl_apply(f, arena, &rl);
                        for (uint32_t k = 0; k < dead.count; k++)
                            if (dead.items[k]->block) ir_remove(dead.items[k]);
                        round = true;
                        changed = true;
                        break;
                    }
                }

                /* Scan across pure non-memory, non-calling ops to find the next begin_access. */
                IrInst *a2 = NULL;
                for (IrInst *mid = e1->next; mid; mid = mid->next) {
                    if (mid->op == IR_DEBUG_VALUE_OP) continue;
                    if (mid->op == IR_BEGIN_ACCESS_OP) {
                        a2 = mid;
                        break;
                    }
                    if (!is_pure_no_trap_inst(mid)) break;
                }
                if (!a2) continue;
                if (a2->operand_count != 1 || a2->result_count != 1) continue;
                if (a2->operands[0] != a1->operands[0] ||
                    a2->at.flags != a1->at.flags ||
                    a2->results[0]->ty != a1->results[0]->ty)
                    continue;
                IrInst *e2 = NULL;
                IrValue *val2 = NULL;
                bool store2 = false, only_loads2 = false;
                if (!scan_simple_access_span(a2, &e2, &val2, &store2, &only_loads2))
                    continue;

                IrAccess k1 = (IrAccess)a1->at.number;
                IrAccess k2 = (IrAccess)a2->at.number;
                IrValue *acc1 = a1->results[0];
                IrValue *acc2 = a2->results[0];

                /* Case 1: a1 produced a known trivial value and a2 is a pure read-only access
                 * to the exact same base address -> forward value and remove a2 completely. */
                if (k2 == IR_ACCESS_READ && only_loads2 && val1 &&
                    val1->own == IR_NONE && !val1->is_addr) {
                    bool all_match = true;
                    for (IrInst *cur = a2->next; cur && cur != e2; cur = cur->next) {
                        if (is_trivial_load(cur) && cur->operands[0] == acc2) {
                            if (cur->results[0]->ty != val1->ty) {
                                all_match = false;
                                break;
                            }
                        }
                    }
                    if (all_match) {
                        ReplList rl = {0};
                        InstVec dead = {0};
                        for (IrInst *cur = a2->next; cur && cur != e2; cur = cur->next) {
                            if (is_trivial_load(cur) && cur->operands[0] == acc2) {
                                repl_add(arena, &rl, cur->results[0], val1);
                                *ONE_PUSH(arena, &dead) = cur;
                            } else if (cur->op == IR_DEBUG_VALUE_OP) {
                                for (uint32_t n = 0; n < cur->operand_count; n++)
                                    if (cur->operands[n] == acc2) *ONE_PUSH(arena, &dead) = cur;
                            }
                        }
                        if (rl.old_v.count) (void)repl_apply(f, arena, &rl);
                        for (uint32_t k = 0; k < dead.count; k++)
                            if (dead.items[k]->block) ir_remove(dead.items[k]);
                        ir_remove(e2);
                        ir_remove(a2);
                        round = true;
                        changed = true;
                        break;
                    }
                }

                /* Case 2: Merge a1 and a2 into a single access spanning [a1..e2]. */
                if (k1 == IR_ACCESS_MODIFY || k2 == IR_ACCESS_MODIFY)
                    a1->at.number = IR_ACCESS_MODIFY;
                if (val1 && val1->own == IR_NONE && !val1->is_addr) {
                    ReplList rl = {0};
                    InstVec dead = {0};
                    for (IrInst *cur = a2->next; cur && cur != e2; cur = cur->next) {
                        if (is_trivial_store(cur) && cur->operands[1] == acc2) break;
                        if (is_trivial_load(cur) && cur->operands[0] == acc2 &&
                            cur->results[0]->ty == val1->ty) {
                            repl_add(arena, &rl, cur->results[0], val1);
                            *ONE_PUSH(arena, &dead) = cur;
                        }
                    }
                    if (rl.old_v.count) (void)repl_apply(f, arena, &rl);
                    for (uint32_t k = 0; k < dead.count; k++)
                        if (dead.items[k]->block) ir_remove(dead.items[k]);
                }
                ReplList arl = {0};
                repl_add(arena, &arl, acc2, acc1);
                (void)repl_apply(f, arena, &arl);
                ir_remove(e1);
                ir_remove(a2);
                round = true;
                changed = true;
                break;
            }
            if (!round) break;
        }
    }
    return changed;
}

/* =========================================================================
 * Combined Driver
 * ========================================================================= */

bool ir_opt_cfg_pass(IrModule *m, IrFunc *f, Arena *arena) {
    if (!f || f->is_declaration || f->refused || !f->blocks.count || !f->value_count)
        return false;
    bool changed = false;
    for (uint32_t round = 0; round < CFG_MAX_OPT_ROUNDS; round++) {
        bool r = false;
        r |= cfg_fold_const_globals(m, f, arena);
        r |= cfg_optional_tests(m, f, arena);
        r |= cfg_lower_equatable_match(m, f, arena);
        r |= cfg_coalesce_accesses(m, f, arena);
        r |= ir_opt_cfg_temp_rvalue_elim(m, f, arena);
        r |= ir_opt_cfg_rle(m, f, arena);
        r |= ir_opt_cfg_dse(m, f, arena);
        r |= ir_opt_cfg_fold_switches(m, f, arena);
        r |= ir_opt_cfg_jump_thread(m, f, arena);
        r |= ir_opt_cfg_simplify(m, f, arena);
        if (!r) break;
        changed = true;
    }
    return changed;
}
