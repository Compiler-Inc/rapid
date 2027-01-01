/*
 * ir_opt_utf8.c: general canonical IR passes for byte-scanning loops and
 * short-circuit/nothrow call cleanup:
 *
 *   1. inline_nothrow_small_calls: inline small single-block direct calls
 *      that are guaranteed not to throw (either sig->error == NULL or call is
 *      marked IR_F_NOTHROW with a throw-free single-block body ending in
 *      IR_RETURN_OP), allowing trivial LIFO-balanced alloc_stack pairs.
 *   2. cleanup_dead_stack_closures: remove dead on-stack partial_apply and
 *      thin_to_thick closures whose transitive uses are only pure wrappers or
 *      cleanup ops (convert_escape, convert_function, copy_value, begin_borrow,
 *      end_borrow, move_value, mark_dependence, end_lifetime, destroy_value,
 *      dealloc_stack) and whose captures carry no ownership.
 *   3. simplify_inverted_cond_br: fold `cond_br (xor_Int1(x, 1)), T, F` and
 *      equivalent `cmp_eq_Int1`/`cmp_ne_Int1` inversions by swapping edges.
 *   4. eliminate_loop_bounds_checks: for small natural loops with a monotonic
 *      +1 Int64 index `0 <= i < limit` and a hoisted Array fast-path guard
 *      `(base_rp != null, slow_bb traps if base_rp != null)` checking
 *      `cmp_uge_Int64(i, hb_count)`, emit a single preheader check
 *      `(base_rp != null && limit <= hb_count)` dispatching to a cloned fast
 *      loop with the per-iteration bounds check removed, while keeping the
 *      original loop untouched for bridged/non-native or out-of-bounds cases.
 */
#include "ir_opt_utf8.h"
#include "ir_opt.h"
#include "ir_loop.h"
#include "ir_pass.h"
#include "tl.h"

#include <stdio.h>
#include <string.h>

typedef ONE_VEC(IrInst *) InstVec;
typedef ONE_VEC(IrValue *) ValVec;

enum {
    UTF8_OPT_MAX_INLINE_INSTS  = 48u,
    UTF8_OPT_MAX_INLINE_ALLOCS = 8u,
    UTF8_OPT_MAX_INLINE_SITES  = 24u,
    UTF8_OPT_MAX_BLOCKS        = 512u,
    UTF8_OPT_MAX_LOOP_BLOCKS   = 128u,
    UTF8_OPT_MAX_LOOP_INSTS    = 800u,
    UTF8_OPT_MAX_LOOPS         = 16u,
};

static bool keep_debug_scopes(const IrModule *m) {
    return m && m->cx && m->cx->options && m->cx->options->debug_variables;
}

static bool sv_same_cstr(StrView s, const char *lit) {
    size_t n = strlen(lit);
    return s.len == n && (n == 0 || memcmp(s.ptr, lit, n) == 0);
}

static bool parse_u64_decimal(StrView s, uint64_t *out) {
    if (!s.ptr || !s.len) return false;
    uint64_t v = 0;
    for (uint32_t k = 0; k < s.len; k++) {
        unsigned c = (unsigned)s.ptr[k];
        if (c < '0' || c > '9') return false;
        unsigned d = c - '0';
        if (v > (UINT64_MAX - d) / 10u) return false;
        v = v * 10u + d;
    }
    *out = v;
    return true;
}

static bool get_int_lit(const IrValue *v, uint64_t *out) {
    if (!v || !v->def || v->def->op != IR_INTEGER_LITERAL_OP) return false;
    return parse_u64_decimal(v->def->at.text, out);
}

static bool is_builtin_i1(const Ty *ty) {
    return ty && ty_is(ty, TY_BUILTIN) && sv_same_cstr(ty->as.builtin, "Int1");
}

static bool is_builtin_i64(const Ty *ty) {
    return ty && ty_is(ty, TY_BUILTIN) && sv_same_cstr(ty->as.builtin, "Int64");
}

static bool is_swift_int_ty(const Ty *ty) {
    if (!ty || !ty_is(ty, TY_NOMINAL)) return false;
    const Dcl *d = ty_decl(ty);
    return d && d->kind == DCL_STRUCT && d->parent &&
           sv_same_cstr(d->parent->name, "Swift") && sv_same_cstr(d->name, "Int");
}

static bool is_ptr_in_list(const void *p, const void *const *list, uint32_t n) {
    for (uint32_t k = 0; k < n; k++) {
        if (list[k] == p) return true;
    }
    return false;
}

/* ---- Pass 1: small single-block nothrow direct-call inliner ---- */

static bool is_pure_inline_builtin(const IrInst *ci) {
    if (ci->op != IR_BUILTIN_OP) return false;
    IrBuiltin id = ir_find_builtin(ci->at.text);
    switch (id) {
    case IR_BI_ADD: case IR_BI_SUB: case IR_BI_MUL:
    case IR_BI_SDIV: case IR_BI_UDIV: case IR_BI_SREM: case IR_BI_UREM:
    case IR_BI_AND: case IR_BI_OR: case IR_BI_XOR:
    case IR_BI_SHL: case IR_BI_ASHR: case IR_BI_LSHR:
    case IR_BI_SADD_O: case IR_BI_UADD_O:
    case IR_BI_SSUB_O: case IR_BI_USUB_O:
    case IR_BI_SMUL_O: case IR_BI_UMUL_O:
    case IR_BI_CMP: case IR_BI_FCMP:
    case IR_BI_FADD: case IR_BI_FSUB: case IR_BI_FMUL: case IR_BI_FDIV: case IR_BI_FNEG:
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
        return true;
    default:
        return false;
    }
}

static bool is_std_int_lit_callee(const IrInst *ci) {
    if (!ci || ci->op != IR_APPLY_OP || ci->result_count != 1 || ci->operand_count < 2)
        return false;
    const IrValue *cv = ci->operands[0];
    if (!cv || !cv->def || cv->def->op != IR_FUNCTION_REF_OP || !cv->def->at.func ||
        !cv->def->at.func->symbol)
        return false;
    const char *s = cv->def->at.func->symbol;
    /* Allow pure stdlib Int/UInt/Bool literal constructors and scalar equality operators
     * whose callee is non-throwing. */
    if (cv->def->at.func->sig && cv->def->at.func->sig->error) return false;
    if (strstr(s, "22_builtinIntegerLiteral") || strstr(s, "22_builtinBooleanLiteral"))
        return true;
    return strcmp(s, "$ss5UInt8V2eeoiySbAB_ABtFZ") == 0 ||
           strcmp(s, "$ss5UInt8V2neoiySbAB_ABtFZ") == 0 ||
           strcmp(s, "$ss4Int8V2eeoiySbAB_ABtFZ") == 0 ||
           strcmp(s, "$ss6UInt16V2eeoiySbAB_ABtFZ") == 0 ||
           strcmp(s, "$ss5Int16V2eeoiySbAB_ABtFZ") == 0 ||
           strcmp(s, "$ss6UInt32V2eeoiySbAB_ABtFZ") == 0 ||
           strcmp(s, "$ss5Int32V2eeoiySbAB_ABtFZ") == 0 ||
           strcmp(s, "$ss6UInt64V2eeoiySbAB_ABtFZ") == 0 ||
           strcmp(s, "$ss5Int64V2eeoiySbAB_ABtFZ") == 0 ||
           strcmp(s, "$sSi2eeoiySbSi_SitFZ") == 0 ||
           strcmp(s, "$sSu2eeoiySbSu_SutFZ") == 0 ||
           strcmp(s, "$sSb2eeoiySbSb_SbtFZ") == 0 ||
           strcmp(s, "$sSQsE2neoiySbx_xtFZ") == 0;
}

static bool is_allowed_single_block_op(const IrInst *ci) {
    if (ir_op_info[ci->op].flags & IR_OPF_RAW) return false;
    if (ci->op == IR_APPLY_OP) return is_std_int_lit_callee(ci);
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
    case IR_RETURN_OP:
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
    case IR_BUILTIN_OP:
        return is_pure_inline_builtin(ci);
    default:
        return false;
    }
}

static bool can_inline_nothrow_call(const IrModule *m, const IrFunc *caller, const IrInst *call,
                                    const IrFunc **callee_out) {
    if (!call || call->op != IR_APPLY_OP || call->result_count != 1) return false;
    uint32_t own = ir_own_operands(call);
    if (own != call->operand_count || own < 1) return false;
    const IrValue *cv = call->operands[0];
    if (!cv || !cv->def || cv->def->op != IR_FUNCTION_REF_OP || !cv->def->at.func) return false;
    const IrFunc *cf = cv->def->at.func;
    if (cf == caller || cf->is_declaration || cf->refused || cf->file_bound || cf->stage != IR_CANONICAL) return false;
    if (dcl_inline_hint(cf->decl) == DCL_INLINE_NEVER) return false;
    if (cf->generics || cf->is_dynamic_replaceable || cf->context || cf->defers.count) return false;
    if (keep_debug_scopes(m) && (caller->scopes.count || cf->scopes.count)) return false;
    if (!cf->sig || cf->sig->async || cf->sig->coro != IR_CORO_NONE || cf->sig->generics ||
        cf->sig->caller_iso || cf->sig->erased_iso)
        return false;
    if (cf->sig->error && !(call->at.flags & IR_F_NOTHROW)) return false;
    if (cf->sig->rep == IR_REP_C || cf->sig->rep == IR_REP_OBJC_METHOD ||
        cf->sig->rep == IR_REP_BLOCK || cf->sig->rep == IR_REP_WITNESS)
        return false;
    if (cf->blocks.count != 1 || !cf->value_count) return false;
    const IrValue *res = call->results[0];
    if (res->is_addr || res->own != IR_NONE) return false;

    const IrBlock *bb = cf->blocks.items[0];
    if (!bb || !bb->last || bb->last->op != IR_RETURN_OP) return false;
    if (own - 1u != bb->params.count) return false;
    for (uint32_t k = 0; k < bb->params.count; k++) {
        const IrValue *p = bb->params.items[k];
        const IrValue *a = call->operands[1 + k];
        if (!p || !a || p->own != IR_NONE || a->own != IR_NONE) return false;
        if (p->is_addr != a->is_addr || p->ty != a->ty) return false;
    }

    const IrValue *stk[UTF8_OPT_MAX_INLINE_ALLOCS];
    uint32_t depth = 0, allocs = 0, count = 0;
    for (const IrInst *ci = bb->first; ci; ci = ci->next) {
        if (++count > UTF8_OPT_MAX_INLINE_INSTS) return false;
        if (!is_allowed_single_block_op(ci)) return false;
        if (ir_own_operands(ci) != ci->operand_count) return false;
        for (uint32_t r = 0; r < ci->result_count; r++) {
            if (ci->results[r]->own != IR_NONE) return false;
        }
        if (ci->op == IR_ALLOC_STACK_OP) {
            if (++allocs > UTF8_OPT_MAX_INLINE_ALLOCS || depth >= UTF8_OPT_MAX_INLINE_ALLOCS)
                return false;
            TlClass cls = tl_class(m->cx, ci->results[0]->ty, cf->generics);
            if (!cls.known || !cls.trivial) return false;
            stk[depth++] = ci->results[0];
        } else if (ci->op == IR_DEALLOC_STACK_OP) {
            if (!depth || stk[depth - 1] != ci->operands[0]) return false;
            depth--;
        } else if (ci->op == IR_RETURN_OP) {
            if (ci->next != NULL || depth != 0 || ci->operand_count != 1) return false;
            const IrValue *rv = ci->operands[0];
            if (!rv || rv->is_addr || rv->own != IR_NONE || rv->ty != res->ty) return false;
        }
    }
    *callee_out = cf;
    return true;
}

static bool inline_nothrow_small_calls(IrModule *m, IrFunc *f, Arena *arena) {
    bool any = false;
    for (uint32_t iter = 0; iter < UTF8_OPT_MAX_INLINE_SITES; iter++) {
        IrInst *target = NULL;
        const IrFunc *cf = NULL;
        for (uint32_t b = 0; b < f->blocks.count && !target; b++) {
            for (IrInst *i = f->blocks.items[b]->first; i; i = i->next) {
                if (can_inline_nothrow_call(m, f, i, &cf)) {
                    target = i;
                    break;
                }
            }
        }
        if (!target || !cf) break;

        uint32_t vcap = cf->value_count;
        IrValue **vmap = ONE_NEW_N(arena, IrValue *, vcap ? vcap : 1);
        const IrBlock *cbb = cf->blocks.items[0];
        for (uint32_t k = 0; k < cbb->params.count; k++) {
            vmap[cbb->params.items[k]->id] = target->operands[1 + k];
        }

        IrValue *ret_val = NULL;
        bool ok = true;
        for (const IrInst *ci = cbb->first; ci; ci = ci->next) {
            if (ci->op == IR_RETURN_OP) {
                ret_val = vmap[ci->operands[0]->id];
                break;
            }
            IrValue **ops = ci->operand_count ? ONE_NEW_N(arena, IrValue *, ci->operand_count) : NULL;
            for (uint32_t k = 0; k < ci->operand_count; k++) {
                uint32_t id = ci->operands[k]->id;
                if (id >= vcap || !vmap[id]) { ok = false; break; }
                ops[k] = vmap[id];
            }
            if (!ok) break;
            IrAttrs at = ci->at;
            if (ci->op == IR_ALLOC_STACK_OP) at.decl = NULL;
            const Ty **rtypes = NULL;
            uint32_t rcount = 0;
            if (ci->op == IR_BUILTIN_OP && ci->result_count) {
                rtypes = ONE_NEW_N(arena, const Ty *, ci->result_count);
                for (uint32_t r = 0; r < ci->result_count; r++) rtypes[r] = ci->results[r]->ty;
                rcount = ci->result_count;
            }
            IrInst *ni = ir_insert_before(target, ci->op, ops, ci->operand_count, &at, rtypes, rcount);
            if (!ni || ni->result_count != ci->result_count) { ok = false; break; }
            for (uint32_t r = 0; r < ci->result_count; r++) vmap[ci->results[r]->id] = ni->results[r];
        }
        if (!ok || !ret_val) break;

        uint32_t vc = f->value_count;
        IrValue **by = ONE_NEW_N(arena, IrValue *, vc ? vc : 1);
        by[target->results[0]->id] = ret_val;
        ir_replace_uses(f, by);
        ir_remove(target);
        any = true;
    }
    return any;
}

/* ---- Pass 2: dead on-stack closure cleanup ---- */

static bool is_closure_wrapper_op(IrOp op) {
    switch (op) {
    case IR_CONVERT_ESCAPE_OP:
    case IR_CONVERT_FUNCTION_OP:
    case IR_COPY_VALUE_OP:
    case IR_BEGIN_BORROW_OP:
    case IR_MOVE_VALUE_OP:
    case IR_MARK_DEPENDENCE_OP:
        return true;
    default:
        return false;
    }
}

static bool is_closure_cleanup_op(IrOp op) {
    switch (op) {
    case IR_END_BORROW_OP:
    case IR_END_LIFETIME_OP:
    case IR_DEALLOC_STACK_OP:
    case IR_DESTROY_VALUE_OP:
        return true;
    default:
        return false;
    }
}

static bool is_dead_closure_root(const IrInst *i) {
    if (!i || !i->block || i->result_count != 1) return false;
    if (i->op == IR_THIN_TO_THICK_OP) return i->operand_count == 1 && i->operands[0]->own == IR_NONE;
    if (i->op == IR_PARTIAL_APPLY_OP && (i->at.flags & IR_F_ON_STACK)) {
        for (uint32_t k = 0; k < i->operand_count; k++) {
            if (i->operands[k]->own != IR_NONE) return false;
        }
        return true;
    }
    return false;
}

static bool collect_dead_closure_tree(IrFunc *f, Arena *arena, IrInst *root,
                                      const bool *pinned, uint32_t pinned_cap,
                                      InstVec *out_order) {
    ValVec vals = {0};
    InstVec insts = {0};
    *ONE_PUSH(arena, &vals) = root->results[0];
    *ONE_PUSH(arena, &insts) = root;

    for (uint32_t vi = 0; vi < vals.count; vi++) {
        const IrValue *v = vals.items[vi];
        if (v->id < pinned_cap && pinned[v->id]) return false;
        if (v->uses == 0) continue;

        uint32_t found = 0;
        for (uint32_t b = 0; b < f->blocks.count; b++) {
            for (IrInst *u = f->blocks.items[b]->first; u; u = u->next) {
                uint32_t matches = 0;
                for (uint32_t k = 0; k < u->operand_count; k++) {
                    if (u->operands[k] == v) matches++;
                }
                if (!matches) continue;
                found += matches;
                if (is_closure_cleanup_op(u->op)) {
                    if (u->operand_count != 1 || u->result_count != 0) return false;
                } else if (is_closure_wrapper_op(u->op)) {
                    if (u->result_count != 1 || u->operands[0] != v) return false;
                    if (u->operand_count == 2 && u->op == IR_MARK_DEPENDENCE_OP &&
                        u->operands[1]->own != IR_NONE)
                        return false;
                    if (!is_ptr_in_list(u->results[0], (const void *const *)vals.items, vals.count))
                        *ONE_PUSH(arena, &vals) = u->results[0];
                } else {
                    return false;
                }
                if (!is_ptr_in_list(u, (const void *const *)insts.items, insts.count))
                    *ONE_PUSH(arena, &insts) = u;
            }
        }
        if (found != v->uses) return false;
    }

    /* Append in reverse discovery order so users are removed before defs. */
    out_order->count = 0;
    for (uint32_t k = insts.count; k > 0; k--) {
        *ONE_PUSH(arena, out_order) = insts.items[k - 1];
    }
    return true;
}

static bool cleanup_dead_stack_closures(IrModule *m, IrFunc *f, Arena *arena) {
    bool keep = keep_debug_scopes(m);
    uint32_t pinned_cap = f->value_count;
    bool *pinned = ONE_NEW_N(arena, bool, pinned_cap ? pinned_cap : 1);
    if (keep) {
        for (uint32_t s = 0; s < f->scopes.count; s++) {
            const IrValue *v = f->scopes.items[s]->value;
            if (v && v->id < pinned_cap) pinned[v->id] = true;
        }
    }

    bool any = false;
    InstVec to_rm = {0};
    for (uint32_t iter = 0; iter < 16u; iter++) {
        bool round = false;
        for (uint32_t b = 0; b < f->blocks.count; b++) {
            for (IrInst *i = f->blocks.items[b]->first; i; ) {
                IrInst *next = i->next;
                if (is_dead_closure_root(i) &&
                    collect_dead_closure_tree(f, arena, i, pinned, pinned_cap, &to_rm)) {
                    for (uint32_t k = 0; k < to_rm.count; k++) {
                        if (to_rm.items[k]->block) {
                            if (to_rm.items[k] == next) next = next->next;
                            ir_remove(to_rm.items[k]);
                        }
                    }
                    round = true;
                    any = true;
                    break;
                }
                i = next;
            }
            if (round) break;
        }
        if (!round) break;
    }
    return any;
}

/* ---- Pass 3: inverted cond_br simplification ---- */

static bool unwrap_bool_inversion(const IrValue *cond, IrValue **inner_out, bool *flip_out) {
    if (!cond || !cond->def || cond->def->op != IR_BUILTIN_OP) return false;
    const IrInst *d = cond->def;
    if (d->operand_count != 2 || d->result_count != 1) return false;
    uint64_t lit = 0;
    if (sv_same_cstr(d->at.text, "xor_Int1")) {
        if (get_int_lit(d->operands[1], &lit) && (lit & 1u) == 1u &&
            is_builtin_i1(d->operands[0]->ty)) {
            *inner_out = d->operands[0];
            *flip_out = true;
            return true;
        }
        if (get_int_lit(d->operands[0], &lit) && (lit & 1u) == 1u &&
            is_builtin_i1(d->operands[1]->ty)) {
            *inner_out = d->operands[1];
            *flip_out = true;
            return true;
        }
        return false;
    }
    bool is_eq = sv_same_cstr(d->at.text, "cmp_eq_Int1");
    bool is_ne = !is_eq && sv_same_cstr(d->at.text, "cmp_ne_Int1");
    if (!is_eq && !is_ne) return false;
    IrValue *x = NULL;
    if (get_int_lit(d->operands[1], &lit) && is_builtin_i1(d->operands[0]->ty)) {
        x = d->operands[0];
    } else if (get_int_lit(d->operands[0], &lit) && is_builtin_i1(d->operands[1]->ty)) {
        x = d->operands[1];
    } else {
        return false;
    }
    *inner_out = x;
    *flip_out = is_eq ? ((lit & 1u) == 0u) : ((lit & 1u) == 1u);
    return true;
}

/* ---- Pass 3b: thread bool joins straight into conditional branches ---- */

static bool is_swift_bool_ty(const Ty *ty) {
    if (!ty || !ty_is(ty, TY_NOMINAL)) return false;
    const Dcl *d = ty_decl(ty);
    return d && d->kind == DCL_STRUCT && d->parent &&
           sv_same_cstr(d->parent->name, "Swift") && sv_same_cstr(d->name, "Bool");
}

static IrValue *unwrap_bool_to_i1(IrValue *v) {
    for (int d = 0; d < 4 && v && v->def; d++) {
        if (v->def->op == IR_STRUCT_OP && v->def->operand_count == 1 &&
            is_swift_bool_ty(v->ty) && is_builtin_i1(v->def->operands[0]->ty)) {
            return v->def->operands[0];
        }
        if ((v->def->op == IR_COPY_VALUE_OP || v->def->op == IR_MOVE_VALUE_OP ||
             v->def->op == IR_BEGIN_BORROW_OP || v->def->op == IR_UNCHECKED_OWNERSHIP_OP) &&
            v->def->operand_count == 1) {
            v = v->def->operands[0];
            continue;
        }
        break;
    }
    return is_builtin_i1(v ? v->ty : NULL) ? v : NULL;
}

static bool match_cond_br_join(const IrBlock *jb, IrValue **param_out, const Dcl **bool_field_out,
                               IrBlock **t_out, IrBlock **f_out) {
    if (!jb || jb->params.count != 1 || !jb->first || !jb->last) return false;
    IrValue *p = jb->params.items[0];
    if (!p || p->own != IR_NONE || p->uses != 1u) return false;
    IrInst *term = jb->last;
    if (term->op != IR_COND_BR_OP || term->at.succ_count != 2 || term->operand_count != 1)
        return false;
    if (term->at.succs[0].count != 0 || term->at.succs[1].count != 0) return false;
    IrBlock *tb = term->at.succs[0].block;
    IrBlock *fb = term->at.succs[1].block;
    if (!tb || !fb || tb == jb || fb == jb) return false;

    const Dcl *bf = NULL;
    if (jb->first == term && is_builtin_i1(p->ty) && term->operands[0] == p) {
        bf = NULL;
    } else if (jb->first->next == term && jb->first->op == IR_STRUCT_EXTRACT_OP &&
               jb->first->operand_count == 1 && jb->first->operands[0] == p &&
               jb->first->result_count == 1 && jb->first->results[0] == term->operands[0] &&
               jb->first->results[0]->uses == 1u &&
               is_builtin_i1(term->operands[0]->ty) && is_swift_bool_ty(p->ty)) {
        bf = jb->first->at.decl;
    } else {
        return false;
    }
    *param_out = p;
    *bool_field_out = bf;
    *t_out = tb;
    *f_out = fb;
    return true;
}

/* Returns 1 if `arg` is known true on edge pred -> jb, 0 if known false, -1 otherwise. */
static int known_bool_on_edge(const IrBlock *pred, const IrBlock *jb, IrValue *arg,
                              const Dcl *bool_field) {
    IrValue *bit = unwrap_bool_to_i1(arg);
    if (bit) {
        uint64_t c = 0;
        if (get_int_lit(bit, &c)) return (int)(c & 1u);
    }
    /* Check if `pred` itself is the unique true/false target of a dominating `cond_br` on `arg`. */
    if (pred->preds.count == 1) {
        const IrBlock *gp = pred->preds.items[0];
        const IrInst *gt = gp ? gp->last : NULL;
        if (gt && gt->op == IR_COND_BR_OP && gt->at.succ_count == 2 && gt->operand_count >= 1) {
            IrValue *gc = gt->operands[0];
            bool match = (bit && gc == bit);
            if (!match && bool_field && gc->def && gc->def->op == IR_STRUCT_EXTRACT_OP &&
                gc->def->operand_count == 1 && gc->def->at.decl == bool_field &&
                gc->def->operands[0] == arg) {
                match = true;
            }
            if (match) {
                (void)jb;
                if (gt->at.succs[0].block == pred && gt->at.succs[1].block != pred) return 1;
                if (gt->at.succs[1].block == pred && gt->at.succs[0].block != pred) return 0;
            }
        }
    }
    return -1;
}

bool ir_opt_thread_bool_joins(IrModule *m, IrFunc *f) {
    if (f->blocks.count < 3 || (f->sig && (f->sig->coro != IR_CORO_NONE || f->sig->async)))
        return false;
    bool changed = false;
    ir_preds(f);
    for (uint32_t pass = 0; pass < 4u; pass++) {
        bool round = false;
        for (uint32_t bi = 1; bi < f->blocks.count; bi++) {
            IrBlock *jb = f->blocks.items[bi];
            IrValue *jp = NULL;
            const Dcl *bf = NULL;
            IrBlock *tb = NULL, *fb = NULL;
            if (!match_cond_br_join(jb, &jp, &bf, &tb, &fb)) continue;

            for (uint32_t pi = 0; pi < jb->preds.count; pi++) {
                IrBlock *pb = jb->preds.items[pi];
                IrInst *pt = pb ? pb->last : NULL;
                /* Short-circuit lowering can pass the tested bit itself
                 * to the join on just one edge. That edge already knows
                 * the answer, even if the other predecessors do not. */
                if (pt && pt->op == IR_COND_BR_OP && pt->at.succ_count == 2 &&
                    pt->operand_count == 2) {
                    uint32_t edge = pt->at.succs[0].block == jb ? 0u : 1u;
                    IrSucc *s = &pt->at.succs[edge];
                    if (s->block != jb || s->count != 1 || s->first != 1 ||
                        pt->at.succs[1 - edge].count ||
                        unwrap_bool_to_i1(pt->operands[1]) != pt->operands[0]) continue;
                    IrValue *bit = pt->operands[0];
                    IrBlock *yes = edge == 0 ? tb : pt->at.succs[0].block;
                    IrBlock *no = edge == 1 ? fb : pt->at.succs[1].block;
                    IrB builder = {.m = m, .f = f, .block = pb, .loc = pt->loc,
                                   .scope = pt->scope, .implicit = true};
                    ir_remove(pt);
                    irb_cond_br(&builder, bit, yes, no);
                    round = true;
                    continue;
                }
                if (!pt || pt->op != IR_BR_OP || pt->at.succ_count != 1 ||
                    pt->at.succs[0].block != jb || pt->operand_count != 1)
                    continue;
                IrValue *arg = pt->operands[0];
                int known = known_bool_on_edge(pb, jb, arg, bf);
                SrcLoc loc = pt->loc;
                const IrScope *sc = pt->scope;
                IrB b = {.m = m, .f = f, .block = pb, .loc = loc, .scope = sc, .implicit = true};

                if (known == 1 || known == 0) {
                    ir_remove(pt);
                    irb_br(&b, known == 1 ? tb : fb, NULL, 0);
                    round = true;
                } else {
                    IrValue *bit = unwrap_bool_to_i1(arg);
                    if (!bit && bf && is_swift_bool_ty(arg->ty)) {
                        IrInst *ex = ir_insert_before(pt, IR_STRUCT_EXTRACT_OP, &arg, 1,
                                                      &(IrAttrs){.decl = bf}, NULL, 0);
                        bit = (ex && ex->result_count == 1) ? ex->results[0] : NULL;
                    }
                    if (!bit) continue;
                    ir_remove(pt);
                    irb_cond_br(&b, bit, tb, fb);
                    round = true;
                }
            }
            if (round) {
                changed = true;
                ir_preds(f);
                break;
            }
        }
        if (!round) break;
    }
    return changed;
}

static bool simplify_inverted_cond_br(IrFunc *f) {
    bool changed = false;
    for (uint32_t b = 0; b < f->blocks.count; b++) {
        IrInst *term = f->blocks.items[b]->last;
        if (!term || term->op != IR_COND_BR_OP || term->at.succ_count != 2 || !term->operand_count)
            continue;
        IrValue *old_c = term->operands[0];
        IrValue *inner = NULL;
        bool flip = false;
        if (!unwrap_bool_inversion(old_c, &inner, &flip)) continue;
        if (flip) {
            IrSucc s0 = term->at.succs[0];
            IrSucc s1 = term->at.succs[1];
            uint32_t own = ir_own_operands(term);
            if (s0.count || s1.count) {
                uint32_t total = own + s0.count + s1.count;
                if (total != term->operand_count || !f->module || !f->module->cx) continue;
                Arena *perma = f->module->cx->arena;
                IrValue **new_ops = ONE_NEW_N(perma, IrValue *, total);
                uint32_t w = 0;
                for (uint32_t k = 0; k < own; k++) new_ops[w++] = term->operands[k];
                uint32_t f0 = w;
                for (uint32_t k = 0; k < s1.count; k++) new_ops[w++] = term->operands[s1.first + k];
                uint32_t f1 = w;
                for (uint32_t k = 0; k < s0.count; k++) new_ops[w++] = term->operands[s0.first + k];
                s1.first = f0;
                s0.first = f1;
                term->operands = new_ops;
            }
            term->at.succs[0] = s1;
            term->at.succs[1] = s0;
        }
        if (old_c->uses) old_c->uses--;
        term->operands[0] = inner;
        inner->uses++;
        changed = true;
    }
    return changed;
}

/* ---- Pass 4: hoisted loop bounds-check elimination ---- */

typedef struct Utf8Loop {
    IrBlock *header;
    IrBlock **blocks;
    bool *in_loop;
    uint32_t block_count;
} Utf8Loop;

static bool is_in_utf8_loop(const Utf8Loop *l, uint32_t bcap, const IrBlock *b) {
    return b && b->id < bcap && l->in_loop[b->id];
}

static IrValue *strip_int_wrap(IrValue *v) {
    for (int d = 0; d < 4 && v && v->def; d++) {
        if (v->def->op == IR_STRUCT_EXTRACT_OP && v->def->operand_count == 1 &&
            is_builtin_i64(v->ty) && is_swift_int_ty(v->def->operands[0]->ty)) {
            IrValue *s = v->def->operands[0];
            if (s->def && s->def->op == IR_STRUCT_OP && s->def->operand_count == 1 &&
                is_builtin_i64(s->def->operands[0]->ty)) {
                v = s->def->operands[0];
                continue;
            }
            return s;
        }
        if ((v->def->op == IR_COPY_VALUE_OP || v->def->op == IR_MOVE_VALUE_OP ||
             v->def->op == IR_BEGIN_BORROW_OP || v->def->op == IR_UNCHECKED_OWNERSHIP_OP) &&
            v->def->operand_count == 1) {
            v = v->def->operands[0];
            continue;
        }
        break;
    }
    return v;
}

static bool is_zero_or_nonneg_int_lit(const IrValue *v, const IrValue *hdr_param) {
    if (is_swift_int_ty(hdr_param->ty)) {
        if (!v || !v->def || v->def->op != IR_STRUCT_OP || v->def->operand_count != 1) return false;
        v = v->def->operands[0];
    }
    uint64_t val = 0;
    if (!get_int_lit(v, &val)) return false;
    return val <= UINT64_C(0x7FFFFFFFFFFFFFFF);
}

static IrValue *unwrap_slot_root(IrValue *addr) {
    for (int d = 0; d < 4 && addr && addr->def; d++) {
        if (addr->def->op == IR_BEGIN_ACCESS_OP && !(addr->def->at.flags & IR_F_DYNAMIC) &&
            addr->def->operand_count == 1) {
            addr = addr->def->operands[0];
            continue;
        }
        break;
    }
    if (addr && addr->def && addr->def->op == IR_ALLOC_STACK_OP) return addr;
    return NULL;
}

static bool is_load_of_slot(const IrValue *v, const IrValue *slot) {
    if (!v || !slot || !v->def) return false;
    IrValue *cur = (IrValue *)v;
    for (int d = 0; d < 4 && cur && cur->def; d++) {
        if (cur->def->op == IR_STRUCT_EXTRACT_OP && cur->def->operand_count == 1 &&
            is_builtin_i64(cur->ty) && is_swift_int_ty(cur->def->operands[0]->ty)) {
            cur = cur->def->operands[0];
            continue;
        }
        if ((cur->def->op == IR_COPY_VALUE_OP || cur->def->op == IR_MOVE_VALUE_OP ||
             cur->def->op == IR_BEGIN_BORROW_OP || cur->def->op == IR_UNCHECKED_OWNERSHIP_OP) &&
            cur->def->operand_count == 1) {
            cur = cur->def->operands[0];
            continue;
        }
        break;
    }
    if (!cur || !cur->def || cur->def->op != IR_LOAD_OP || cur->def->operand_count != 1)
        return false;
    return unwrap_slot_root(cur->def->operands[0]) == slot;
}

static bool match_slot_add_one_load(const IrValue *next_v, const IrValue *slot,
                                    const IrValue **load_out) {
    const IrValue *w = next_v;
    if (is_swift_int_ty(slot->ty)) {
        if (!w || !w->def || w->def->op != IR_STRUCT_OP || w->def->operand_count != 1) return false;
        w = w->def->operands[0];
    }
    if (!w || !w->def) return false;
    const IrInst *add_i = NULL;
    if (w->def->op == IR_BUILTIN_OP && sv_same_cstr(w->def->at.text, "add_Int64")) {
        add_i = w->def;
    } else if (w->def->op == IR_TUPLE_EXTRACT_OP && w->def->at.index == 0 &&
               w->def->operand_count == 1 && w->def->operands[0]->def &&
               w->def->operands[0]->def->op == IR_BUILTIN_OP &&
               sv_same_cstr(w->def->operands[0]->def->at.text, "sadd_with_overflow_Int64")) {
        add_i = w->def->operands[0]->def;
    } else {
        return false;
    }
    if (add_i->operand_count < 2) return false;
    uint64_t c0 = 0, c1 = 0;
    if (is_load_of_slot(add_i->operands[0], slot) && get_int_lit(add_i->operands[1], &c1) && c1 == 1) {
        if (load_out) *load_out = add_i->operands[0];
        return true;
    }
    if (is_load_of_slot(add_i->operands[1], slot) && get_int_lit(add_i->operands[0], &c0) && c0 == 1) {
        if (load_out) *load_out = add_i->operands[1];
        return true;
    }
    return false;
}

static const IrValue *unwrap_local_int_val(const IrValue *v, const IrValue *slot) {
    const IrValue *gv = v;
    for (int step = 0; step < 6 && gv && gv->def && gv->def->operand_count == 1; step++) {
        IrOp op = gv->def->op;
        if (op == IR_STRUCT_OP || op == IR_STRUCT_EXTRACT_OP) {
            gv = gv->def->operands[0];
            continue;
        }
        if (op == IR_LOAD_OP && gv->def->operands[0] &&
            gv->def->operands[0]->def &&
            gv->def->operands[0]->def->op == IR_ALLOC_STACK_OP &&
            gv->def->operands[0] != slot) {
            const IrValue *tmp = gv->def->operands[0];
            const IrInst *found_st = NULL;
            bool ok = true;
            for (const IrInst *ii = gv->def->prev; ii; ii = ii->prev) {
                if (ii->op == IR_STORE_OP && ii->operand_count == 2 && ii->operands[1] == tmp) {
                    if (found_st) { ok = false; break; }
                    found_st = ii;
                    break;
                }
                if (ii->op == IR_APPLY_OP || ii->op == IR_BEGIN_APPLY_OP) {
                    ok = false; break;
                }
            }
            if (ok && found_st) {
                gv = found_st->operands[0];
                continue;
            }
        }
        break;
    }
    return gv;
}

/* True if `v` equals `st_w` or `add_Int64(load(slot), 1)` (unwrapping Swift.Int
 * and single-store local temp `alloc_stack`s produced by inlining). */
static bool match_slot_next_val(const IrValue *v, const IrValue *st_w,
                                const IrValue *slot, const IrValue *load_v) {
    const IrValue *gv = unwrap_local_int_val(v, slot);
    if (gv == st_w) return true;
    if (gv && gv->def && gv->def->op == IR_BUILTIN_OP &&
        sv_same_cstr(gv->def->at.text, "add_Int64") && gv->def->operand_count == 2) {
        const IrValue *o0 = unwrap_local_int_val(gv->def->operands[0], slot);
        const IrValue *o1 = unwrap_local_int_val(gv->def->operands[1], slot);
        uint64_t c = 0;
        if (get_int_lit(o1, &c) && c == 1) {
            if ((load_v && o0 == load_v) || is_load_of_slot(o0, slot))
                return true;
        }
        if (get_int_lit(o0, &c) && c == 1) {
            if ((load_v && o1 == load_v) || is_load_of_slot(o1, slot))
                return true;
        }
    }
    return false;
}

static bool same_int_val(const IrValue *a, const IrValue *b) {
    if (a == b) return true;
    if (a && b && a->def && b->def &&
        a->def->op == IR_STRUCT_EXTRACT_OP && b->def->op == IR_STRUCT_EXTRACT_OP &&
        a->def->operand_count == 1 && b->def->operand_count == 1 &&
        a->def->at.decl == b->def->at.decl &&
        a->def->operands[0] == b->def->operands[0])
        return true;
    return false;
}

/* True if `val` (unwrapping Swift.Bool) is `cmp_slt_Int64(next_val, limit)`. */
static bool is_slt_next_limit(const IrValue *val, const IrValue *limit,
                              const IrValue *slot, const IrValue *st_w,
                              const IrValue *load_v) {
    if (!val || !val->def) return false;
    const IrValue *cv = val;
    if (cv->def->op == IR_STRUCT_OP && cv->def->operand_count == 1)
        cv = cv->def->operands[0];
    if (!cv || !cv->def || cv->def->op != IR_BUILTIN_OP ||
        !sv_same_cstr(cv->def->at.text, "cmp_slt_Int64") || cv->def->operand_count != 2)
        return false;
    return same_int_val(cv->def->operands[1], limit) &&
           match_slot_next_val(cv->def->operands[0], st_w, slot, load_v);
}

/* True if `val` (unwrapping Swift.Bool) is integer literal 0 (false). */
static bool is_bool_false_lit(const IrValue *val) {
    if (!val || !val->def) return false;
    const IrValue *cv = val;
    if (cv->def->op == IR_STRUCT_OP && cv->def->operand_count == 1)
        cv = cv->def->operands[0];
    uint64_t z = 1;
    return get_int_lit(cv, &z) && z == 0;
}

/* True if `arg` is guaranteed false at the end of `pb` (either literal 0, or
 * the condition value along the false edge of `pb`'s sole predecessor). */
static bool is_edge_false_arg(const IrBlock *pb, const IrValue *arg) {
    if (is_bool_false_lit(arg)) return true;
    if (!pb || pb->preds.count != 1) return false;
    const IrBlock *pp = pb->preds.items[0];
    if (!pp || !pp->last || pp->last->op != IR_COND_BR_OP || pp->last->at.succ_count != 2)
        return false;
    if (pp->last->at.succs[1].block != pb) return false;
    const IrValue *c = arg;
    if (c && c->def && c->def->op == IR_STRUCT_OP && c->def->operand_count == 1)
        c = c->def->operands[0];
    return c == pp->last->operands[0];
}

/* True if `gc` in `gb` is a block parameter (from a short-circuit `&&` join)
 * whose only non-false incoming edges pass `cmp_slt_Int64(next_val, limit)`. */
static bool match_short_circuit_lt_guard_rec(const IrBlock *gb, const IrValue *gc,
                                             const IrValue *limit, const IrValue *slot,
                                             const IrValue *st_w, const IrValue *load_v,
                                             uint32_t depth) {
    if (!gb || !gc || !gb->params.count || depth > 4u) return false;
    const IrValue *bp = gc;
    if (bp->def && bp->def->op == IR_STRUCT_EXTRACT_OP && bp->def->operand_count == 1)
        bp = bp->def->operands[0];
    if (!bp || bp->def || bp->block != gb) return false;
    uint32_t pidx = UINT32_MAX;
    for (uint32_t k = 0; k < gb->params.count; k++) {
        if (gb->params.items[k] == bp) { pidx = k; break; }
    }
    if (pidx == UINT32_MAX || !gb->preds.count) return false;
    uint32_t n_slt = 0;
    for (uint32_t p = 0; p < gb->preds.count; p++) {
        const IrBlock *pb = gb->preds.items[p];
        const IrInst *pt = pb ? pb->last : NULL;
        if (!pt) return false;
        for (uint32_t s = 0; s < pt->at.succ_count; s++) {
            if (pt->at.succs[s].block != gb) continue;
            if (pt->at.succs[s].count <= pidx) return false;
            const IrValue *arg = pt->operands[pt->at.succs[s].first + pidx];
            if (is_edge_false_arg(pb, arg)) continue;
            if (is_slt_next_limit(arg, limit, slot, st_w, load_v)) {
                n_slt++;
                continue;
            }
            if (match_short_circuit_lt_guard_rec(pb, arg, limit, slot, st_w, load_v, depth + 1u)) {
                n_slt++;
                continue;
            }
            return false;
        }
    }
    return n_slt > 0;
}

static bool slot_store_can_reach_bb(const Utf8Loop *nl, uint32_t bcap, Arena *arena,
                                    IrBlock *src_bb, IrBlock *target_bb);

/* True if no store to `slot` can execute between `guard_bb`'s terminator and
 * `st` along any in-loop path from `lt_bb` to `st->block` (and `st` is the
 * first store to `slot` in `st->block`). */
static bool no_slot_store_on_path(const Utf8Loop *nl, uint32_t bcap, Arena *arena,
                                  const IrBlock *guard_bb, const IrValue *guard_load,
                                  IrBlock *lt_bb, const IrInst *st, const IrValue *slot) {
    if (guard_load && guard_load->def && guard_load->def->block == guard_bb) {
        for (const IrInst *ci = guard_load->def->next; ci; ci = ci->next) {
            if (ci->op == IR_STORE_OP && ci->operand_count >= 2 &&
                unwrap_slot_root(ci->operands[1]) == slot)
                return false;
        }
    }
    for (const IrInst *ci = st->block->first; ci && ci != st; ci = ci->next) {
        if (ci->op == IR_STORE_OP && ci->operand_count >= 2 &&
            unwrap_slot_root(ci->operands[1]) == slot)
            return false;
    }
    if (lt_bb == st->block) return true;
    /* Reverse DFS/BFS? Forward from lt_bb tracking nodes that can reach st->block
     * is simple: check every block in nl that is reachable from lt_bb without
     * crossing hdr and can reach st->block without crossing hdr. */
    bool *from_lt = ONE_NEW_N(arena, bool, bcap ? bcap : 1);
    IrBlock **wq = ONE_NEW_N(arena, IrBlock *, nl->block_count);
    uint32_t qh = 0, qt = 0;
    from_lt[lt_bb->id] = true;
    wq[qt++] = lt_bb;
    while (qh < qt) {
        IrBlock *cur = wq[qh++];
        if (cur == st->block || !cur->last) continue;
        for (uint32_t s = 0; s < cur->last->at.succ_count; s++) {
            IrBlock *dst = cur->last->at.succs[s].block;
            if (!dst || dst == nl->header || !is_in_utf8_loop(nl, bcap, dst)) continue;
            if (!from_lt[dst->id]) {
                from_lt[dst->id] = true;
                wq[qt++] = dst;
            }
        }
    }
    if (!from_lt[st->block->id]) return false;
    for (uint32_t k = 0; k < nl->block_count; k++) {
        IrBlock *bb = nl->blocks[k];
        if (!bb || !from_lt[bb->id] || bb == st->block) continue;
        bool reaches_st = (bb == lt_bb) || slot_store_can_reach_bb(nl, bcap, arena, bb, st->block);
        if (!reaches_st) continue;
        for (const IrInst *ci = bb->first; ci; ci = ci->next) {
            if (ci->op == IR_STORE_OP && ci->operand_count >= 2 &&
                unwrap_slot_root(ci->operands[1]) == slot)
                return false;
        }
    }
    return true;
}

static bool is_sole_live_pred(const IrBlock *pred, const IrBlock *dst) {
    if (!pred || !dst) return false;
    bool saw = false;
    for (uint32_t i = 0; i < dst->preds.count; i++) {
        const IrBlock *p = dst->preds.items[i];
        if (!p) continue;
        if (p == pred) { saw = true; continue; }
        /* Allow dead orphaned blocks left behind by `thread_cond_br_joins`. */
        if (p->preds.count == 0) continue;
        return false;
    }
    return saw;
}

/* True if `st`'s block is strictly guarded inside `nl` by `cmp_slt_Int64(v, limit)`
 * (true edge) or `cmp_sge_Int64(v, limit)` (false edge), where `v` equals
 * `strip_int_wrap(st->operands[0])` (or an equivalent `load(slot) + 1` with no
 * intervening store to `slot`). */
static bool is_store_guarded_lt_limit(const Utf8Loop *nl, const IrDom *dom, uint32_t bcap,
                                      Arena *arena,
                                      const IrInst *st, const IrValue *limit,
                                      const IrValue *slot, const IrValue *load_v) {
    if (!st || !st->block || !limit || !slot) return false;
    IrValue *st_w = strip_int_wrap(st->operands[0]);
    for (uint32_t k = 0; k < nl->block_count; k++) {
        IrBlock *gb = nl->blocks[k];
        IrInst *gt = gb ? gb->last : NULL;
        if (!gt || gt->op != IR_COND_BR_OP || gt->at.succ_count != 2) continue;
        IrValue *gc = gt->operands[0];
        if (!gc) continue;
        if (match_short_circuit_lt_guard_rec(gb, gc, limit, slot, st_w, load_v, 0u)) {
            IrBlock *lt_bb = gt->at.succs[0].block;
            if (lt_bb && is_in_utf8_loop(nl, bcap, lt_bb) && is_sole_live_pred(gb, lt_bb) &&
                ir_dominates(dom, lt_bb, st->block))
                return true;
            continue;
        }
        if (!gc->def || gc->def->op != IR_BUILTIN_OP || gc->def->operand_count != 2)
            continue;
        bool g_slt = sv_same_cstr(gc->def->at.text, "cmp_slt_Int64");
        bool g_sge = !g_slt && sv_same_cstr(gc->def->at.text, "cmp_sge_Int64");
        if (!g_slt && !g_sge) continue;
        if (!same_int_val(gc->def->operands[1], limit)) continue;
        IrValue *gv = strip_int_wrap(gc->def->operands[0]);
        bool val_ok = (gv == st_w);
        const IrValue *guard_slot_load = NULL;
        if (!val_ok && load_v && gv && gv->def && gv->def->op == IR_BUILTIN_OP &&
            sv_same_cstr(gv->def->at.text, "add_Int64") && gv->def->operand_count == 2) {
            uint64_t c = 0;
            if ((gv->def->operands[0] == load_v && get_int_lit(gv->def->operands[1], &c) && c == 1) ||
                (gv->def->operands[1] == load_v && get_int_lit(gv->def->operands[0], &c) && c == 1)) {
                val_ok = true;
            } else if (get_int_lit(gv->def->operands[1], &c) && c == 1 &&
                       is_load_of_slot(gv->def->operands[0], slot)) {
                guard_slot_load = gv->def->operands[0];
            } else if (get_int_lit(gv->def->operands[0], &c) && c == 1 &&
                       is_load_of_slot(gv->def->operands[1], slot)) {
                guard_slot_load = gv->def->operands[1];
            }
        }
        if (!val_ok && !guard_slot_load) continue;
        IrBlock *lt_bb = g_slt ? gt->at.succs[0].block : gt->at.succs[1].block;
        if (!lt_bb || !is_in_utf8_loop(nl, bcap, lt_bb) || !is_sole_live_pred(gb, lt_bb))
            continue;
        if (!ir_dominates(dom, lt_bb, st->block)) continue;
        if (val_ok || no_slot_store_on_path(nl, bcap, arena, gb, guard_slot_load, lt_bb, st, slot))
            return true;
    }
    return false;
}

static bool slot_store_can_reach_bb(const Utf8Loop *nl, uint32_t bcap, Arena *arena,
                                    IrBlock *src_bb, IrBlock *target_bb) {
    if (!src_bb || !target_bb || src_bb == target_bb) return false;
    bool *seen = ONE_NEW_N(arena, bool, bcap ? bcap : 1);
    IrBlock **wq = ONE_NEW_N(arena, IrBlock *, nl->block_count);
    uint32_t qh = 0, qt = 0;
    seen[src_bb->id] = true;
    wq[qt++] = src_bb;
    while (qh < qt) {
        IrBlock *cur = wq[qh++];
        const IrInst *ct = cur->last;
        if (!ct) continue;
        for (uint32_t s = 0; s < ct->at.succ_count; s++) {
            IrBlock *dst = ct->at.succs[s].block;
            if (!dst || dst == nl->header || !is_in_utf8_loop(nl, bcap, dst)) continue;
            if (dst == target_bb) return true;
            if (!seen[dst->id]) {
                seen[dst->id] = true;
                wq[qt++] = dst;
            }
        }
    }
    return false;
}

static bool is_callee_param_readonly(const IrFunc *cf, uint32_t param_idx) {
    if (!cf || cf->is_declaration || cf->refused || cf->is_dynamic_replaceable ||
        cf->stage != IR_CANONICAL)
        return false;
    if (!cf->blocks.count || !cf->value_count) return false;
    const IrBlock *entry = cf->blocks.items[0];
    if (!entry || param_idx >= entry->params.count) return false;
    const IrValue *p = entry->params.items[param_idx];
    if (!p) return false;
    if (!p->is_addr) return true;
    /* Track non-dynamic begin_access aliases of `p` (fixed small list). */
    const IrValue *aliases[16];
    uint32_t na = 0;
    aliases[na++] = p;
    for (int pass = 0; pass < 3; pass++) {
        bool ch = false;
        for (uint32_t bi = 0; bi < cf->blocks.count; bi++) {
            for (const IrInst *ci = cf->blocks.items[bi]->first; ci; ci = ci->next) {
                if (ci->op == IR_BEGIN_ACCESS_OP && !(ci->at.flags & IR_F_DYNAMIC) &&
                    ci->operand_count == 1 && ci->result_count == 1 &&
                    is_ptr_in_list(ci->operands[0], (const void *const *)aliases, na) &&
                    !is_ptr_in_list(ci->results[0], (const void *const *)aliases, na)) {
                    if (na >= 16) return false;
                    aliases[na++] = ci->results[0];
                    ch = true;
                }
            }
        }
        if (!ch) break;
    }
    for (uint32_t bi = 0; bi < cf->blocks.count; bi++) {
        for (const IrInst *ci = cf->blocks.items[bi]->first; ci; ci = ci->next) {
            for (uint32_t k = 0; k < ci->operand_count; k++) {
                const IrValue *op = ci->operands[k];
                if (!is_ptr_in_list(op, (const void *const *)aliases, na)) continue;
                bool ok = false;
                if (ci->op == IR_LOAD_OP && k == 0 && ci->result_count == 1) ok = true;
                else if (ci->op == IR_BEGIN_ACCESS_OP && !(ci->at.flags & IR_F_DYNAMIC) && k == 0) ok = true;
                else if (ci->op == IR_END_ACCESS_OP && k == 0 && op != p) ok = true;
                else if (ci->op == IR_DEBUG_VALUE_OP || ci->op == IR_FIX_LIFETIME_OP) ok = true;
                if (!ok) return false;
            }
        }
    }
    return true;
}

static bool verify_non_escaping_slot_loop(IrFunc *f, Arena *arena, const Utf8Loop *nl,
                                          const IrDom *dom, uint32_t bcap,
                                          IrValue *slot, IrValue *limit, IrBlock *single_ph,
                                          IrInst ***stores_out, uint32_t *store_count_out) {
    uint32_t vc = f->value_count;
    bool *is_alias = ONE_NEW_N(arena, bool, vc ? vc : 1);
    if (slot->id >= vc) return false;
    is_alias[slot->id] = true;
    for (int pass = 0; pass < 4; pass++) {
        bool ch = false;
        for (uint32_t bi = 0; bi < f->blocks.count; bi++) {
            for (IrInst *i = f->blocks.items[bi]->first; i; i = i->next) {
                if (i->op == IR_BEGIN_ACCESS_OP && !(i->at.flags & IR_F_DYNAMIC) &&
                    i->operand_count == 1 && i->result_count == 1 &&
                    i->operands[0]->id < vc && i->results[0]->id < vc &&
                    is_alias[i->operands[0]->id] && !is_alias[i->results[0]->id]) {
                    is_alias[i->results[0]->id] = true;
                    ch = true;
                }
            }
        }
        if (!ch) break;
    }

    ONE_VEC(IrInst *) loop_stores = {0};
    ONE_VEC(const IrValue *) loop_loads = {0};
    uint32_t outside_stores = 0;
    bool outside_init_ok = false;
    IrBlock *init_bb = NULL;
    for (uint32_t bi = 0; bi < f->blocks.count; bi++) {
        IrBlock *bb = f->blocks.items[bi];
        bool in_l = is_in_utf8_loop(nl, bcap, bb);
        for (IrInst *i = bb->first; i; i = i->next) {
            for (uint32_t k = 0; k < i->operand_count; k++) {
                const IrValue *op = i->operands[k];
                if (!op || op->id >= vc || !is_alias[op->id]) continue;
                bool ok = false;
                if (i->op == IR_LOAD_OP && k == 0 && i->result_count == 1) ok = true;
                else if (i->op == IR_STORE_OP && k == 1 && i->operand_count >= 2 && i->operands[0] != op) {
                    ok = true;
                    if (in_l) {
                        const IrValue *lv = NULL;
                        if (!match_slot_add_one_load(i->operands[0], slot, &lv)) return false;
                        *ONE_PUSH(arena, &loop_stores) = i;
                        *ONE_PUSH(arena, &loop_loads) = lv;
                    } else {
                        outside_stores++;
                        init_bb = bb;
                        outside_init_ok = is_zero_or_nonneg_int_lit(i->operands[0], slot);
                    }
                } else if (i->op == IR_BEGIN_ACCESS_OP && !(i->at.flags & IR_F_DYNAMIC) && k == 0) ok = true;
                else if (i->op == IR_END_ACCESS_OP && k == 0 && op != slot) ok = true;
                else if (i->op == IR_DEALLOC_STACK_OP && k == 0 && op == slot) ok = true;
                else if (i->op == IR_DEBUG_VALUE_OP || i->op == IR_FIX_LIFETIME_OP) ok = true;
                else if (i->op == IR_APPLY_OP && k >= 1 && i->operand_count >= 2 &&
                         i->operands[0] && i->operands[0]->def &&
                         i->operands[0]->def->op == IR_FUNCTION_REF_OP &&
                         i->operands[0]->def->at.func &&
                         is_callee_param_readonly(i->operands[0]->def->at.func, k - 1u)) {
                    /* Ensure no duplicate alias of `slot` is passed in another arg
                     * (which could alias across params) and the call is a safe direct call. */
                    bool dup = false;
                    for (uint32_t k2 = 1; k2 < i->operand_count; k2++) {
                        if (k2 != k && i->operands[k2] && i->operands[k2]->id < vc &&
                            is_alias[i->operands[k2]->id]) {
                            dup = true; break;
                        }
                    }
                    if (!dup) ok = true;
                }
                if (!ok) return false;
            }
        }
    }
    if (!loop_stores.count) return false;
    if (loop_stores.count > 1) {
        /* With multiple +1 stores in the loop, keep `0 <= slot <= limit` by
         * induction: any store that can reach another store inside the same
         * iteration (without returning through `hdr`) must be guarded by
         * `cmp_slt_Int64(new_val, limit)` so `0 <= slot < limit` still holds. */
        for (uint32_t a = 0; a < loop_stores.count; a++) {
            IrInst *sa = loop_stores.items[a];
            bool can_reach_other = false;
            for (uint32_t b = 0; b < loop_stores.count; b++) {
                IrInst *sb = loop_stores.items[b];
                if (a == b) {
                    if (slot_store_can_reach_bb(nl, bcap, arena, sa->block, sa->block))
                        can_reach_other = true;
                    continue;
                }
                if (sa->block == sb->block) {
                    for (IrInst *it = sa->next; it; it = it->next) {
                        if (it == sb) { can_reach_other = true; break; }
                    }
                } else if (slot_store_can_reach_bb(nl, bcap, arena, sa->block, sb->block)) {
                    can_reach_other = true;
                }
            }
            if (can_reach_other &&
                !is_store_guarded_lt_limit(nl, dom, bcap, arena, sa, limit, slot, loop_loads.items[a]))
                return false;
        }
    }

    /* Accept either a unique non-negative constant init dominating single_ph,
     * or a matching init inside single_ph itself. */
    if (!single_ph) return false;
    bool found_init = false;
    if (outside_stores == 1 && outside_init_ok && init_bb && ir_dominates(dom, init_bb, single_ph)) {
        found_init = true;
    } else {
        for (const IrInst *i = single_ph->last; i; i = i->prev) {
            if (i->op == IR_STORE_OP && i->operand_count >= 2 &&
                i->operands[1]->id < vc && is_alias[i->operands[1]->id]) {
                if (!is_zero_or_nonneg_int_lit(i->operands[0], slot)) return false;
                found_init = true;
                break;
            }
        }
    }
    if (!found_init) return false;
    *stores_out = loop_stores.items;
    *store_count_out = loop_stores.count;
    return true;
}

static bool match_idx_increment_by_one(const IrValue *next_v, const IrValue *hdr_param) {
    const IrValue *w = next_v;
    if (is_swift_int_ty(hdr_param->ty)) {
        if (!w || !w->def || w->def->op != IR_STRUCT_OP || w->def->operand_count != 1) return false;
        w = w->def->operands[0];
    }
    if (!w || !w->def) return false;

    const IrInst *add_i = NULL;
    if (w->def->op == IR_BUILTIN_OP && sv_same_cstr(w->def->at.text, "add_Int64")) {
        add_i = w->def;
    } else if (w->def->op == IR_TUPLE_EXTRACT_OP && w->def->at.index == 0 &&
               w->def->operand_count == 1 && w->def->operands[0]->def &&
               w->def->operands[0]->def->op == IR_BUILTIN_OP &&
               sv_same_cstr(w->def->operands[0]->def->at.text, "sadd_with_overflow_Int64")) {
        add_i = w->def->operands[0]->def;
    } else {
        return false;
    }
    if (add_i->operand_count < 2) return false;
    uint64_t c0 = 0, c1 = 0;
    IrValue *lhs = strip_int_wrap(add_i->operands[0]);
    IrValue *rhs = strip_int_wrap(add_i->operands[1]);
    if (lhs == hdr_param && get_int_lit(add_i->operands[1], &c1) && c1 == 1) return true;
    if (rhs == hdr_param && get_int_lit(add_i->operands[0], &c0) && c0 == 1) return true;
    return false;
}

static IrBlock *value_def_bb(const IrValue *v) {
    if (!v) return NULL;
    return v->def ? v->def->block : v->block;
}

/* The loop cloners remap values and blocks. An opener would also need
 * a fresh type identity throughout the cloned instructions. */
static bool opens_type(IrOp op) {
    return op == IR_OPEN_EXISTENTIAL_ADDR_OP || op == IR_OPEN_EXISTENTIAL_REF_OP ||
           op == IR_OPEN_EXISTENTIAL_META_OP || op == IR_OPEN_ERROR_BOX_OP || op == IR_OPEN_PACK_ELEMENT_OP;
}

static bool is_safe_clone_inst(const IrInst *i) {
    if (!i) return false;
    if ((ir_op_info[i->op].flags & IR_OPF_RAW) || opens_type(i->op)) return false;
    switch (i->op) {
    case IR_ALLOC_STACK_OP:
    case IR_DEALLOC_STACK_OP:
    case IR_RETURN_OP:
    case IR_THROW_OP:
    case IR_TRY_APPLY_OP:
    case IR_BEGIN_APPLY_OP:
    case IR_END_APPLY_OP:
    case IR_ABORT_APPLY_OP:
    case IR_AWAIT_CONTINUATION_OP:
        return false;
    default:
        return true;
    }
}

static bool is_safe_edge_term_op(IrOp op) {
    return op == IR_BR_OP || op == IR_COND_BR_OP || op == IR_SWITCH_VALUE_OP ||
           op == IR_SWITCH_ENUM_OP;
}

static bool utf8_get_masked_max(const IrValue *v, uint64_t *max_out, uint32_t depth) {
    if (!v || depth >= 6u) return false;
    for (uint32_t step = 0; step < 8u && v && v->def && v->def->operand_count == 1; step++) {
        IrOp op = v->def->op;
        if (op == IR_STRUCT_EXTRACT_OP || op == IR_STRUCT_OP ||
            op == IR_COPY_VALUE_OP || op == IR_MOVE_VALUE_OP ||
            op == IR_UNCHECKED_OWNERSHIP_OP) {
            v = v->def->operands[0];
            continue;
        }
        break;
    }
    if (!v || !v->def || v->def->op != IR_BUILTIN_OP) return false;
    const IrInst *d = v->def;
    IrBuiltin id = ir_find_builtin(d->at.text);
    if (id == IR_BI_AND && d->operand_count == 2) {
        uint64_t m = 0;
        if ((get_int_lit(d->operands[1], &m) || get_int_lit(d->operands[0], &m)) &&
            m < (uint64_t)INT64_MAX) {
            *max_out = m;
            return true;
        }
        return false;
    }
    if ((id == IR_BI_ZEXT || id == IR_BI_ZEXT_OR) && d->operand_count == 1) {
        const IrValue *src = d->operands[0];
        if (!src || !src->ty || !ty_is(src->ty, TY_BUILTIN)) return false;
        StrView bn = src->ty->as.builtin;
        uint64_t smax = 0;
        if (sv_same_cstr(bn, "Int8")) smax = 0xFFu;
        else if (sv_same_cstr(bn, "Int16")) smax = 0xFFFFu;
        else if (sv_same_cstr(bn, "Int32")) smax = 0xFFFFFFFFu;
        else return false;
        uint64_t inner = 0;
        if (utf8_get_masked_max(src, &inner, depth + 1u) && inner < smax) smax = inner;
        if (smax < (uint64_t)INT64_MAX) {
            *max_out = smax;
            return true;
        }
        return false;
    }
    return false;
}

static bool utf8_find_nonnull_guard(const IrBlock *slow_bb, const Utf8Loop *nl, uint32_t bcap,
                                    const IrDom *dom, const IrBlock *hdr, IrValue **base_out) {
    for (const IrInst *si = slow_bb->first; si; si = si->next) {
        if (si->op != IR_COND_FAIL_OP || si->operand_count != 1) continue;
        const IrValue *sc = si->operands[0];
        if (!sc || !sc->def || sc->def->op != IR_BUILTIN_OP ||
            !sv_same_cstr(sc->def->at.text, "cmp_ne_Int64") || sc->def->operand_count != 2)
            continue;
        for (int side = 0; side < 2; side++) {
            const IrValue *pa = sc->def->operands[side];
            const IrValue *pz = sc->def->operands[1 - side];
            uint64_t z = 1;
            if (!get_int_lit(pz, &z) || z != 0) continue;
            if (pa->def && pa->def->op == IR_BUILTIN_OP &&
                sv_same_cstr(pa->def->at.text, "ptrtoint_Int64") &&
                pa->def->operand_count == 1) {
                IrValue *cand_base = pa->def->operands[0];
                IrBlock *base_bb = value_def_bb(cand_base);
                if (base_bb && !is_in_utf8_loop(nl, bcap, base_bb) &&
                    ir_dominates(dom, base_bb, hdr)) {
                    *base_out = cand_base;
                    return true;
                }
            }
        }
    }
    return false;
}

static bool try_bce_clone_loop(IrModule *m, IrFunc *f, Arena *arena, const Utf8Loop *nl,
                               const IrDom *dom, uint32_t bcap) {
    IrBlock *hdr = nl->header;
    if (!hdr || hdr == f->blocks.items[0] || !hdr->last) return false;
    if (nl->block_count < 2 || nl->block_count > UTF8_OPT_MAX_LOOP_BLOCKS) return false;
    if (f->blocks.count + nl->block_count + 4 > UTF8_OPT_MAX_BLOCKS) return false;
    if (hdr->last->op != IR_COND_BR_OP || hdr->last->at.succ_count != 2) return false;

    /* Allow trivial alloc_stack/dealloc_stack pairs that stay strictly inside the loop
     * (verified by the LCSSA check below so no slot address escapes outside the loop).
     * Check that every alloc_stack is trivial and every dealloc_stack frees a slot
     * allocated inside this same loop. */
    uint32_t vcap_alloc = f->value_count;
    bool *alloc_in_loop = ONE_NEW_N(arena, bool, vcap_alloc ? vcap_alloc : 1);
    for (uint32_t k = 0; k < nl->block_count; k++) {
        IrBlock *bb = nl->blocks[k];
        if (!bb || !bb->last) return false;
        for (IrInst *i = bb->first; i; i = i->next) {
            if (i->op == IR_ALLOC_STACK_OP && i->result_count == 1 && i->results[0]->id < vcap_alloc) {
                TlClass cls = tl_class(m->cx, i->results[0]->ty, f->generics);
                if (!cls.known || !cls.trivial) return false;
                alloc_in_loop[i->results[0]->id] = true;
            }
        }
    }
    uint32_t total_insts = 0;
    for (uint32_t k = 0; k < nl->block_count; k++) {
        IrBlock *bb = nl->blocks[k];
        for (IrInst *i = bb->first; i; i = i->next) {
            if (++total_insts > UTF8_OPT_MAX_LOOP_INSTS) return false;
            if (i->op == IR_ALLOC_STACK_OP) {
                if (i->operand_count != 0 || i->result_count != 1) return false;
                continue;
            }
            if (i->op == IR_DEALLOC_STACK_OP) {
                if (i->operand_count != 1 || i->operands[0]->id >= vcap_alloc ||
                    !alloc_in_loop[i->operands[0]->id])
                    return false;
                continue;
            }
            if (!is_safe_clone_inst(i)) return false;
        }
        /* Every exit edge leaving the loop must be a simple branch with no hidden args. */
        const IrInst *term = bb->last;
        for (uint32_t s = 0; s < term->at.succ_count; s++) {
            const IrBlock *dst = term->at.succs[s].block;
            if (!is_in_utf8_loop(nl, bcap, dst) && !is_safe_edge_term_op(term->op))
                return false;
        }
    }

    /* Require every value defined inside the loop to be trivial (IR_NONE) and used
     * strictly inside the loop (LCSSA check), so cloning never splits live-outs or
     * ARC lifetimes. */
    uint32_t vcap_chk = f->value_count;
    bool *def_in_loop = ONE_NEW_N(arena, bool, vcap_chk ? vcap_chk : 1);
    for (uint32_t k = 0; k < nl->block_count; k++) {
        IrBlock *bb = nl->blocks[k];
        for (uint32_t p = 0; p < bb->params.count; p++) {
            IrValue *pv = bb->params.items[p];
            if (!pv || pv->own != IR_NONE || pv->id >= vcap_chk) return false;
            def_in_loop[pv->id] = true;
        }
        for (IrInst *i = bb->first; i; i = i->next) {
            for (uint32_t r = 0; r < i->result_count; r++) {
                IrValue *rv = i->results[r];
                if (!rv || rv->own != IR_NONE || rv->id >= vcap_chk) return false;
                def_in_loop[rv->id] = true;
            }
        }
    }
    for (uint32_t bi = 0; bi < f->blocks.count; bi++) {
        IrBlock *bb = f->blocks.items[bi];
        if (is_in_utf8_loop(nl, bcap, bb)) continue;
        for (IrInst *i = bb->first; i; i = i->next) {
            for (uint32_t n = 0; n < i->operand_count; n++) {
                const IrValue *op = i->operands[n];
                if (op && op->id < vcap_chk && def_in_loop[op->id]) return false;
            }
        }
    }

    /* Require at least one outside pred, all with safe branch edges and identical edge args. */
    uint32_t outside_preds = 0;
    IrBlock *single_ph = NULL;
    for (uint32_t p = 0; p < hdr->preds.count; p++) {
        IrBlock *pb = hdr->preds.items[p];
        if (is_in_utf8_loop(nl, bcap, pb)) continue;
        if (!pb->last || !is_safe_edge_term_op(pb->last->op)) return false;
        outside_preds++;
        single_ph = pb;
    }
    if (!outside_preds) return false;

    /* Require the header to test `idx < limit` (signed Int64) where `idx` is a header param. */
    IrInst *hterm = hdr->last;
    IrValue *cond = hterm->operands[0];
    if (!cond || !cond->def || cond->def->op != IR_BUILTIN_OP || cond->def->operand_count != 2)
        return false;
    bool is_slt = sv_same_cstr(cond->def->at.text, "cmp_slt_Int64");
    bool is_sge = !is_slt && sv_same_cstr(cond->def->at.text, "cmp_sge_Int64");
    if (!is_slt && !is_sge) return false;

    IrBlock *body_bb = is_slt ? hterm->at.succs[0].block : hterm->at.succs[1].block;
    IrBlock *exit_bb = is_slt ? hterm->at.succs[1].block : hterm->at.succs[0].block;
    if (!is_in_utf8_loop(nl, bcap, body_bb) || is_in_utf8_loop(nl, bcap, exit_bb)) return false;

    IrValue *lhs = strip_int_wrap(cond->def->operands[0]);
    IrValue *rhs = cond->def->operands[1];
    uint32_t idx_param_pos = UINT32_MAX;
    IrValue *idx_p = NULL;
    IrValue *idx_slot = NULL;
    IrInst **idx_stores = NULL;
    uint32_t idx_store_count = 0;

    for (uint32_t k = 0; k < hdr->params.count; k++) {
        if (hdr->params.items[k] == lhs) { idx_param_pos = k; idx_p = hdr->params.items[k]; break; }
    }
    if (idx_param_pos == UINT32_MAX && lhs && lhs->def && lhs->def->op == IR_LOAD_OP &&
        lhs->def->operand_count == 1) {
        IrValue *cand_slot = unwrap_slot_root(lhs->def->operands[0]);
        if (cand_slot && (is_swift_int_ty(cand_slot->ty) || is_builtin_i64(cand_slot->ty))) {
            IrBlock *sbb = value_def_bb(cand_slot);
            if (sbb && !is_in_utf8_loop(nl, bcap, sbb) && ir_dominates(dom, sbb, hdr) &&
                outside_preds == 1 &&
                verify_non_escaping_slot_loop(f, arena, nl, dom, bcap, cand_slot, rhs,
                                              single_ph, &idx_stores, &idx_store_count)) {
                idx_slot = cand_slot;
            }
        }
    }
    if (!idx_p && !idx_slot) return false;
    IrValue *limit = rhs;
    const Dcl *limit_field = NULL;
    IrValue *limit_wrap = NULL;
    if (limit->def && limit->def->op == IR_STRUCT_EXTRACT_OP && limit->def->operand_count == 1 &&
        is_builtin_i64(limit->ty) && is_swift_int_ty(limit->def->operands[0]->ty)) {
        IrValue *sv = limit->def->operands[0];
        IrBlock *sv_bb = value_def_bb(sv);
        if (sv_bb && !is_in_utf8_loop(nl, bcap, sv_bb) && ir_dominates(dom, sv_bb, hdr)) {
            limit_wrap = sv;
            limit_field = limit->def->at.decl;
        }
    }
    if (!is_builtin_i64(limit->ty)) return false;
    IrBlock *lim_bb = limit_wrap ? value_def_bb(limit_wrap) : value_def_bb(limit);
    if (!lim_bb || is_in_utf8_loop(nl, bcap, lim_bb) || !ir_dominates(dom, lim_bb, hdr))
        return false;

    /* For block-param indices, verify every outside edge passes a non-negative constant
     * and every backedge increments by +1. */
    if (idx_p) {
        for (uint32_t p = 0; p < hdr->preds.count; p++) {
            IrBlock *pb = hdr->preds.items[p];
            const IrInst *pt = pb->last;
            if (!pt) return false;
            bool in_l = is_in_utf8_loop(nl, bcap, pb);
            for (uint32_t s = 0; s < pt->at.succ_count; s++) {
                if (pt->at.succs[s].block != hdr) continue;
                if (pt->at.succs[s].count != hdr->params.count) return false;
                IrValue *arg = pt->operands[pt->at.succs[s].first + idx_param_pos];
                if (in_l) {
                    if (strip_int_wrap(arg) != idx_p && !match_idx_increment_by_one(arg, idx_p))
                        return false;
                } else {
                    if (!is_zero_or_nonneg_int_lit(arg, idx_p)) return false;
                }
            }
        }
    }

    /* Find up to 4 loop-invariant `cmp_uge_Int64(idx, hb_count_k)` bounds checks
     * (all guarded by `ptrtoint_Int64(hb_base_rp_k) != 0` in their slow block). */
    enum { BCE_MAX_CHECKS = 4 };
    typedef struct BceIdxCheck {
        IrBlock *check_bb;
        IrBlock *fast_target;
        IrValue *hb_count;
        IrValue *hb_base_rp;
    } BceIdxCheck;
    BceIdxCheck checks[BCE_MAX_CHECKS];
    uint32_t check_count = 0;

    for (uint32_t k = 0; k < nl->block_count && check_count < BCE_MAX_CHECKS; k++) {
        IrBlock *bb = nl->blocks[k];
        if (bb == hdr) continue;
        if (idx_slot) {
            bool is_store_blk = false;
            for (uint32_t si = 0; si < idx_store_count; si++) {
                if (idx_stores[si]->block == bb) { is_store_blk = true; break; }
            }
            if (is_store_blk) continue;
        }
        IrInst *bt = bb->last;
        if (!bt || bt->op != IR_COND_BR_OP || bt->at.succ_count != 2) continue;
        IrValue *bc = bt->operands[0];
        if (!bc || !bc->def || bc->def->op != IR_BUILTIN_OP ||
            !sv_same_cstr(bc->def->at.text, "cmp_uge_Int64") || bc->def->operand_count != 2)
            continue;
        bool idx_match = idx_p
            ? (strip_int_wrap(bc->def->operands[0]) == idx_p)
            : is_load_of_slot(bc->def->operands[0], idx_slot);
        if (!idx_match) continue;
        /* For slot-based indices, ensure no store to the slot happens before check_bb in the iteration. */
        if (idx_slot && idx_store_count) {
            bool store_before = false;
            for (uint32_t si = 0; si < idx_store_count && !store_before; si++) {
                IrBlock *sbb = idx_stores[si]->block;
                if (sbb == bb || ir_dominates(dom, sbb, bb) ||
                    slot_store_can_reach_bb(nl, bcap, arena, sbb, bb))
                    store_before = true;
            }
            if (store_before) continue;
        }
        IrValue *cnt = bc->def->operands[1];
        if (!is_builtin_i64(cnt->ty)) continue;
        IrBlock *cnt_bb = value_def_bb(cnt);
        if (!cnt_bb || is_in_utf8_loop(nl, bcap, cnt_bb) || !ir_dominates(dom, cnt_bb, hdr))
            continue;

        IrBlock *slow_bb = bt->at.succs[0].block;
        IrBlock *fast_bb = bt->at.succs[1].block;
        if (!is_in_utf8_loop(nl, bcap, slow_bb) || !is_in_utf8_loop(nl, bcap, fast_bb)) continue;
        if (bt->at.succs[0].count != 0 || bt->at.succs[1].count != 0) continue;

        /* Find the `ptrtoint_Int64(hb_base_rp) != 0` guard in `slow_bb`. */
        IrValue *cand_base = NULL;
        if (utf8_find_nonnull_guard(slow_bb, nl, bcap, dom, hdr, &cand_base)) {
            checks[check_count++] = (BceIdxCheck){
                .check_bb = bb,
                .fast_target = fast_bb,
                .hb_count = cnt,
                .hb_base_rp = cand_base,
            };
        }
    }
    if (check_count == 0) return false;

    /* Optionally find a secondary loop-invariant bounds check whose index has a
     * proven constant upper bound (e.g. masked `x & 0xFF` or `zext_Int8`). */
    IrBlock *check_bb2 = NULL;
    IrBlock *fast_target2 = NULL;
    IrValue *hb_count2 = NULL;
    IrValue *hb_base_rp2 = NULL;
    uint64_t max_idx2 = 0;

    for (uint32_t k = 0; k < nl->block_count && !check_bb2; k++) {
        IrBlock *bb = nl->blocks[k];
        if (bb == hdr) continue;
        bool is_primary = false;
        for (uint32_t ci = 0; ci < check_count; ci++) {
            if (checks[ci].check_bb == bb) { is_primary = true; break; }
        }
        if (is_primary) continue;
        IrInst *bt = bb->last;
        if (!bt || bt->op != IR_COND_BR_OP || bt->at.succ_count != 2) continue;
        IrValue *bc = bt->operands[0];
        if (!bc || !bc->def || bc->def->op != IR_BUILTIN_OP ||
            !sv_same_cstr(bc->def->at.text, "cmp_uge_Int64") || bc->def->operand_count != 2)
            continue;
        uint64_t mu = 0;
        if (!utf8_get_masked_max(bc->def->operands[0], &mu, 0u)) continue;
        IrValue *cnt2 = bc->def->operands[1];
        if (!is_builtin_i64(cnt2->ty)) continue;
        IrBlock *cnt_bb2 = value_def_bb(cnt2);
        if (!cnt_bb2 || is_in_utf8_loop(nl, bcap, cnt_bb2) || !ir_dominates(dom, cnt_bb2, hdr))
            continue;
        IrBlock *slow_bb2 = bt->at.succs[0].block;
        IrBlock *fast_bb2 = bt->at.succs[1].block;
        if (!is_in_utf8_loop(nl, bcap, slow_bb2) || !is_in_utf8_loop(nl, bcap, fast_bb2)) continue;
        if (bt->at.succs[0].count != 0 || bt->at.succs[1].count != 0) continue;
        IrValue *cand_base2 = NULL;
        if (utf8_find_nonnull_guard(slow_bb2, nl, bcap, dom, hdr, &cand_base2)) {
            check_bb2 = bb;
            fast_target2 = fast_bb2;
            hb_count2 = cnt2;
            hb_base_rp2 = cand_base2;
            max_idx2 = mu;
        }
    }

    const Ty *i64_ty = ty_builtin(m->cx, "Int64");
    const Ty *i1_ty = ty_builtin(m->cx, "Int1");
    if (!i64_ty || !i1_ty) return false;

    /* Ensure we have a single preheader block `ph` ending in `br hdr(args...)`. */
    IrBlock *ph = NULL;
    if (outside_preds == 1 && single_ph->last->op == IR_BR_OP &&
        single_ph->last->at.succ_count == 1 && single_ph->last->at.succs[0].block == hdr) {
        ph = single_ph;
    } else {
        SrcLoc loc = hdr->first ? hdr->first->loc : one_no_loc();
        IrB pb_b = {.m = m, .f = f, .block = NULL, .loc = loc, .implicit = true};
        ph = irb_block(&pb_b);
        uint32_t np = hdr->params.count;
        IrValue **ph_params = np ? ONE_NEW_N(arena, IrValue *, np) : NULL;
        for (uint32_t k = 0; k < np; k++) {
            IrValue *hp = hdr->params.items[k];
            ph_params[k] = irb_param(&pb_b, ph, hp->ty, hp->is_addr, hp->own);
        }
        for (uint32_t p = 0; p < hdr->preds.count; p++) {
            IrBlock *pred = hdr->preds.items[p];
            if (is_in_utf8_loop(nl, bcap, pred)) continue;
            IrInst *pt = pred->last;
            for (uint32_t s = 0; s < pt->at.succ_count; s++) {
                if (pt->at.succs[s].block == hdr) pt->at.succs[s].block = ph;
            }
        }
        irb_at(&pb_b, ph);
        irb_br(&pb_b, hdr, ph_params, np);
    }

    /* Clone ONLY loop blocks reachable from `hdr` after redirecting `check_bb` -> `fast_target`
     * (so `slow_bb` and any cold-only blocks are never cloned). */
    bool *clone_keep = ONE_NEW_N(arena, bool, bcap ? bcap : 1);
    IrBlock **work = ONE_NEW_N(arena, IrBlock *, nl->block_count);
    uint32_t whead = 0, wtail = 0;
    clone_keep[hdr->id] = true;
    work[wtail++] = hdr;
    while (whead < wtail) {
        IrBlock *ob = work[whead++];
        IrBlock *ft = NULL;
        for (uint32_t ci = 0; ci < check_count; ci++) {
            if (checks[ci].check_bb == ob) { ft = checks[ci].fast_target; break; }
        }
        if (!ft && check_bb2 && ob == check_bb2) ft = fast_target2;
        if (ft) {
            if (!clone_keep[ft->id]) {
                clone_keep[ft->id] = true;
                work[wtail++] = ft;
            }
            continue;
        }
        const IrInst *ot = ob->last;
        if (!ot) continue;
        for (uint32_t s = 0; s < ot->at.succ_count; s++) {
            IrBlock *dst = ot->at.succs[s].block;
            if (is_in_utf8_loop(nl, bcap, dst) && !clone_keep[dst->id]) {
                clone_keep[dst->id] = true;
                work[wtail++] = dst;
            }
        }
    }

    /* Ensure no cloned `alloc_stack` loses its `dealloc_stack` inside an uncloned block. */
    for (uint32_t k = 0; k < nl->block_count; k++) {
        IrBlock *ob = nl->blocks[k];
        if (clone_keep[ob->id]) continue;
        for (const IrInst *ci = ob->first; ci; ci = ci->next) {
            if (ci->op == IR_DEALLOC_STACK_OP && ci->operand_count == 1) {
                IrBlock *def_b = value_def_bb(ci->operands[0]);
                if (is_in_utf8_loop(nl, bcap, def_b) && clone_keep[def_b->id]) return false;
            }
        }
    }

    /* Order cloned blocks in RPO starting from `hdr` so every dominating def
     * is emitted before every use inside the cloned loop. */
    IrBlock **rpo_order = ONE_NEW_N(arena, IrBlock *, wtail);
    uint32_t rpo_len = 0;
    {
        bool *vis = ONE_NEW_N(arena, bool, bcap ? bcap : 1);
        IrBlock **stk_b = ONE_NEW_N(arena, IrBlock *, wtail * 2u + 4u);
        uint32_t *stk_s = ONE_NEW_N(arena, uint32_t, wtail * 2u + 4u);
        uint32_t sp = 0;
        vis[hdr->id] = true;
        stk_b[sp] = hdr;
        stk_s[sp] = 0;
        sp++;
        while (sp > 0) {
            IrBlock *ob = stk_b[sp - 1];
            uint32_t si = stk_s[sp - 1];
            IrBlock *ft = NULL;
            for (uint32_t ci = 0; ci < check_count; ci++) {
                if (checks[ci].check_bb == ob) { ft = checks[ci].fast_target; break; }
            }
            if (!ft && check_bb2 && ob == check_bb2) ft = fast_target2;
            if (ft) {
                if (si == 0) {
                    stk_s[sp - 1] = 1;
                    if (!vis[ft->id]) {
                        vis[ft->id] = true;
                        stk_b[sp] = ft;
                        stk_s[sp] = 0;
                        sp++;
                    }
                    continue;
                }
                rpo_order[rpo_len++] = ob;
                sp--;
                continue;
            }
            const IrInst *ot = ob->last;
            if (ot && si < ot->at.succ_count) {
                stk_s[sp - 1] = si + 1u;
                /* Push successors in reverse so RPO keeps early/hot arms
                 * adjacent to the switch rather than the final/default arm. */
                IrBlock *dst = ot->at.succs[ot->at.succ_count - 1u - si].block;
                if (dst && dst->id < bcap && clone_keep[dst->id] && !vis[dst->id]) {
                    vis[dst->id] = true;
                    stk_b[sp] = dst;
                    stk_s[sp] = 0;
                    sp++;
                }
                continue;
            }
            rpo_order[rpo_len++] = ob;
            sp--;
        }
        /* Reverse postorder -> RPO. */
        for (uint32_t a = 0, b = rpo_len; a + 1 < b; a++, b--) {
            IrBlock *tmp = rpo_order[a];
            rpo_order[a] = rpo_order[b - 1];
            rpo_order[b - 1] = tmp;
        }
    }

    uint32_t vcap = f->value_count;
    IrValue **vmap = ONE_NEW_N(arena, IrValue *, vcap ? vcap : 1);
    IrBlock **bmap = ONE_NEW_N(arena, IrBlock *, bcap ? bcap : 1);

    IrB cb = {.m = m, .f = f, .block = NULL, .loc = hdr->first ? hdr->first->loc : one_no_loc(), .implicit = true};
    for (uint32_t k = 0; k < rpo_len; k++) {
        IrBlock *ob = rpo_order[k];
        IrBlock *nb = irb_block(&cb);
        bmap[ob->id] = nb;
        for (uint32_t p = 0; p < ob->params.count; p++) {
            const IrValue *op = ob->params.items[p];
            vmap[op->id] = irb_param(&cb, nb, op->ty, op->is_addr, op->own);
        }
    }

    /* Emit cloned instructions in RPO order, rewriting `check_bb`'s terminator to
     * `br fast_target` and skipping any `dealloc_stack` whose `alloc_stack` belonged
     * to an uncloned block. */
    for (uint32_t k = 0; k < rpo_len; k++) {
        IrBlock *ob = rpo_order[k];
        irb_at(&cb, bmap[ob->id]);
        for (const IrInst *ci = ob->first; ci; ci = ci->next) {
            if (ci == ob->last) {
                IrBlock *ft_o = NULL;
                for (uint32_t k2 = 0; k2 < check_count; k2++) {
                    if (checks[k2].check_bb == ob) { ft_o = checks[k2].fast_target; break; }
                }
                if (!ft_o && check_bb2 && ob == check_bb2) ft_o = fast_target2;
                if (ft_o) {
                    irb_br(&cb, bmap[ft_o->id], NULL, 0);
                    break;
                }
            }
            if (ci->op == IR_DEALLOC_STACK_OP && ci->operand_count == 1) {
                IrValue *ov = ci->operands[0];
                if (is_in_utf8_loop(nl, bcap, value_def_bb(ov)) && !(ov->id < vcap && vmap[ov->id]))
                    continue;
            }
            IrValue **ops = ci->operand_count ? ONE_NEW_N(arena, IrValue *, ci->operand_count) : NULL;
            for (uint32_t n = 0; n < ci->operand_count; n++) {
                IrValue *ov = ci->operands[n];
                IrValue *nv = (ov->id < vcap && vmap[ov->id]) ? vmap[ov->id] : ov;
                if (nv == ov && ov->id < vcap && is_in_utf8_loop(nl, bcap, value_def_bb(ov))) {
                    f->refused = true;
                    return false;
                }
                ops[n] = nv;
            }
            IrAttrs at = ci->at;
            if (ci->op == IR_ALLOC_STACK_OP) at.decl = NULL;
            if (at.succ_count) {
                IrSucc *ns = ONE_NEW_N(arena, IrSucc, at.succ_count);
                for (uint32_t s = 0; s < at.succ_count; s++) {
                    ns[s] = at.succs[s];
                    IrBlock *dst = at.succs[s].block;
                    if (is_in_utf8_loop(nl, bcap, dst)) ns[s].block = bmap[dst->id];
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
            IrInst *ni = irb_inst(&cb, ci->op, ops, ci->operand_count, &at, rtypes, rcount);
            if (!ni || ni->result_count != ci->result_count) {
                f->refused = true;
                return false;
            }
            for (uint32_t r = 0; r < ci->result_count; r++) {
                vmap[ci->results[r]->id] = ni->results[r];
            }
        }
    }

    /* Replace `ph`'s final `br hdr(args...)` with:
     *   if (hb_base_rp != null && limit <= hb_count) goto fast_hdr(args...) else goto hdr(args...) */
    IrInst *ph_br = ph->last;
    uint32_t argc = ph_br->operand_count;
    IrValue **args = argc ? ONE_NEW_N(arena, IrValue *, argc) : NULL;
    for (uint32_t k = 0; k < argc; k++) args[k] = ph_br->operands[k];
    ir_remove(ph_br);

    irb_at(&cb, ph);
    IrValue *ph_limit = limit;
    if (limit_wrap) {
        if (limit_wrap->def && limit_wrap->def->op == IR_STRUCT_OP && limit_wrap->def->operand_count == 1 &&
            is_builtin_i64(limit_wrap->def->operands[0]->ty)) {
            ph_limit = limit_wrap->def->operands[0];
        } else {
            IrInst *ex = irb_inst(&cb, IR_STRUCT_EXTRACT_OP, &limit_wrap, 1,
                                  &(IrAttrs){.decl = limit_field}, NULL, 0);
            if (!ex || ex->result_count != 1) { f->refused = true; return false; }
            ph_limit = ex->results[0];
        }
    }
    IrValue *zero = irb_int(&cb, i64_ty, 0);
    IrValue *all_ok = NULL;
    for (uint32_t ci = 0; ci < check_count; ci++) {
        bool dup = false;
        for (uint32_t prev = 0; prev < ci; prev++) {
            if (checks[prev].hb_base_rp == checks[ci].hb_base_rp &&
                checks[prev].hb_count == checks[ci].hb_count) {
                dup = true;
                break;
            }
        }
        if (dup) continue;
        IrValue *base_i = irb_inst(&cb, IR_BUILTIN_OP, &checks[ci].hb_base_rp, 1,
                                   &(IrAttrs){.text = sv_from_cstr("ptrtoint_Int64")}, &i64_ty, 1)->results[0];
        IrValue *base_ops[2] = {base_i, zero};
        IrValue *base_ok = irb_inst(&cb, IR_BUILTIN_OP, base_ops, 2,
                                    &(IrAttrs){.text = sv_from_cstr("cmp_ne_Int64")}, &i1_ty, 1)->results[0];
        IrValue *lim_ops[2] = {ph_limit, checks[ci].hb_count};
        IrValue *lim_ok = irb_inst(&cb, IR_BUILTIN_OP, lim_ops, 2,
                                   &(IrAttrs){.text = sv_from_cstr("cmp_sle_Int64")}, &i1_ty, 1)->results[0];
        IrValue *and_ops[2] = {base_ok, lim_ok};
        IrValue *ck_ok = irb_inst(&cb, IR_BUILTIN_OP, and_ops, 2,
                                  &(IrAttrs){.text = sv_from_cstr("and_Int1")}, &i1_ty, 1)->results[0];
        if (!all_ok) {
            all_ok = ck_ok;
        } else {
            IrValue *comb_ops[2] = {all_ok, ck_ok};
            all_ok = irb_inst(&cb, IR_BUILTIN_OP, comb_ops, 2,
                              &(IrAttrs){.text = sv_from_cstr("and_Int1")}, &i1_ty, 1)->results[0];
        }
    }
    if (check_bb2 && hb_base_rp2 && hb_count2) {
        IrValue *base2_i = irb_inst(&cb, IR_BUILTIN_OP, &hb_base_rp2, 1,
                                    &(IrAttrs){.text = sv_from_cstr("ptrtoint_Int64")}, &i64_ty, 1)->results[0];
        IrValue *b2_ops[2] = {base2_i, zero};
        IrValue *base2_ok = irb_inst(&cb, IR_BUILTIN_OP, b2_ops, 2,
                                     &(IrAttrs){.text = sv_from_cstr("cmp_ne_Int64")}, &i1_ty, 1)->results[0];
        IrValue *max2_v = irb_int(&cb, i64_ty, (int64_t)max_idx2);
        IrValue *l2_ops[2] = {hb_count2, max2_v};
        IrValue *lim2_ok = irb_inst(&cb, IR_BUILTIN_OP, l2_ops, 2,
                                    &(IrAttrs){.text = sv_from_cstr("cmp_ugt_Int64")}, &i1_ty, 1)->results[0];
        IrValue *a2_ops[2] = {base2_ok, lim2_ok};
        IrValue *ok2 = irb_inst(&cb, IR_BUILTIN_OP, a2_ops, 2,
                                &(IrAttrs){.text = sv_from_cstr("and_Int1")}, &i1_ty, 1)->results[0];
        IrValue *a3_ops[2] = {all_ok, ok2};
        all_ok = irb_inst(&cb, IR_BUILTIN_OP, a3_ops, 2,
                          &(IrAttrs){.text = sv_from_cstr("and_Int1")}, &i1_ty, 1)->results[0];
    }

    IrValue **cb_ops = ONE_NEW_N(arena, IrValue *, 1u + 2u * argc);
    cb_ops[0] = all_ok;
    for (uint32_t k = 0; k < argc; k++) cb_ops[1u + k] = args[k];
    for (uint32_t k = 0; k < argc; k++) cb_ops[1u + argc + k] = args[k];
    IrSucc succs[2] = {
        {.block = bmap[hdr->id], .first = 1u, .count = argc},
        {.block = hdr,           .first = 1u + argc, .count = argc},
    };
    (void)irb_inst(&cb, IR_COND_BR_OP, cb_ops, 1u + 2u * argc,
                   &(IrAttrs){.succs = succs, .succ_count = 2}, NULL, 0);

    ir_preds(f);
    return true;
}

static bool eliminate_loop_bounds_checks(IrModule *m, IrFunc *f, Arena *arena) {
    if (!m->cx || !m->cx->options || m->cx->options->optimize != ONE_LEVEL_SPEED) return false;
    if (f->blocks.count < 3 || f->blocks.count + 6 > UTF8_OPT_MAX_BLOCKS) return false;

    ir_preds(f);
    IrDom *dom = ir_dom(f, arena);
    if (!dom) return false;
    uint32_t bcap = f->block_count;

    Utf8Loop loops[UTF8_OPT_MAX_LOOPS];
    uint32_t loop_count = 0;
    for (uint32_t bi = 0; bi < f->blocks.count && loop_count < UTF8_OPT_MAX_LOOPS; bi++) {
        IrBlock *tail = f->blocks.items[bi];
        if (!tail->last || !tail->last->at.succ_count) continue;
        for (uint32_t s = 0; s < tail->last->at.succ_count; s++) {
            IrBlock *hdr = tail->last->at.succs[s].block;
            if (!hdr || hdr == f->blocks.items[0] || !ir_dominates(dom, hdr, tail)) continue;
            Utf8Loop *nl = NULL;
            for (uint32_t li = 0; li < loop_count; li++) {
                if (loops[li].header == hdr) { nl = &loops[li]; break; }
            }
            if (!nl) {
                if (loop_count >= UTF8_OPT_MAX_LOOPS) break;
                nl = &loops[loop_count++];
                nl->header = hdr;
                nl->in_loop = ONE_NEW_N(arena, bool, bcap ? bcap : 1);
                nl->blocks = ONE_NEW_N(arena, IrBlock *, f->blocks.count);
                nl->block_count = 0;
                nl->in_loop[hdr->id] = true;
                nl->blocks[nl->block_count++] = hdr;
            }
            if (!nl->in_loop[tail->id]) {
                nl->in_loop[tail->id] = true;
                nl->blocks[nl->block_count++] = tail;
                for (uint32_t q = nl->block_count - 1; q < nl->block_count; q++) {
                    IrBlock *cur = nl->blocks[q];
                    if (cur == hdr) continue;
                    for (uint32_t p = 0; p < cur->preds.count; p++) {
                        IrBlock *pb = cur->preds.items[p];
                        if (!pb || pb->id >= bcap || nl->in_loop[pb->id]) continue;
                        if (!ir_dominates(dom, hdr, pb)) continue;
                        nl->in_loop[pb->id] = true;
                        nl->blocks[nl->block_count++] = pb;
                    }
                }
            }
        }
    }
    if (!loop_count) return false;

    /* Sort innermost-first (smallest loop block count first). */
    for (uint32_t a = 0; a < loop_count; a++) {
        for (uint32_t b = a + 1; b < loop_count; b++) {
            if (loops[b].block_count < loops[a].block_count) {
                Utf8Loop tmp = loops[a];
                loops[a] = loops[b];
                loops[b] = tmp;
            }
        }
    }

    bool any = false;
    for (uint32_t li = 0; li < loop_count; li++) {
        if (try_bce_clone_loop(m, f, arena, &loops[li], dom, bcap)) {
            any = true;
            break; /* One clean loop specialization per pass invocation. */
        }
    }
    return any;
}

/* ---- Entry point ---- */

/* ---- General fixed-width Swift integer stdlib lowering ---- */

static uint64_t utf8_width_mask(uint32_t bits) {
    return bits >= 64u ? ~UINT64_C(0) : ((UINT64_C(1) << bits) - 1u);
}

static bool utf8_std_int_info(const Ty *ty, uint32_t *bits_out, bool *signed_out,
                              const char **bi_name_out) {
    if (!ty || !ty_is(ty, TY_NOMINAL)) return false;
    const Dcl *d = ty_decl(ty);
    if (!d || d->kind != DCL_STRUCT || !d->parent || !sv_same_cstr(d->parent->name, "Swift"))
        return false;
    struct Entry { const char *name; uint32_t bits; bool is_signed; const char *bi; };
    static const struct Entry k_tbl[] = {
        {"Int",    64, true,  "Int64"},
        {"UInt",   64, false, "Int64"},
        {"Int64",  64, true,  "Int64"},
        {"UInt64", 64, false, "Int64"},
        {"Int32",  32, true,  "Int32"},
        {"UInt32", 32, false, "Int32"},
        {"Int16",  16, true,  "Int16"},
        {"UInt16", 16, false, "Int16"},
        {"Int8",    8, true,  "Int8"},
        {"UInt8",   8, false, "Int8"},
    };
    for (size_t k = 0; k < sizeof(k_tbl) / sizeof(k_tbl[0]); k++) {
        if (sv_same_cstr(d->name, k_tbl[k].name)) {
            if (bits_out) *bits_out = k_tbl[k].bits;
            if (signed_out) *signed_out = k_tbl[k].is_signed;
            if (bi_name_out) *bi_name_out = k_tbl[k].bi;
            return true;
        }
    }
    return false;
}

static bool utf8_single_builtin_field(IrModule *m, IrFunc *f, const Ty *struct_ty,
                                      const Ty *want_bi, const Dcl **field_out) {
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

static IrValue *utf8_emit_int_const(IrFunc *f, IrInst *before, const Ty *ty,
                                    uint32_t bits, uint64_t val) {
    char buf[32];
    int len = snprintf(buf, sizeof buf, "%llu", (unsigned long long)(val & utf8_width_mask(bits)));
    if (len <= 0) return NULL;
    StrView text = arena_copy_sv(f->module->cx->arena, sv_make(buf, (uint32_t)len));
    IrInst *lit = ir_insert_before(before, IR_INTEGER_LITERAL_OP, NULL, 0,
                                   &(IrAttrs){.ty = ty, .text = text}, NULL, 0);
    return lit && lit->result_count == 1 ? lit->results[0] : NULL;
}

static IrValue *utf8_emit_bi1(IrFunc *f, IrInst *before, const char *bi_name,
                              IrValue *const *ops, uint32_t nops, const Ty *res_ty) {
    StrView text = arena_copy_sv(f->module->cx->arena, sv_from_cstr(bi_name));
    IrInst *ins = ir_insert_before(before, IR_BUILTIN_OP, ops, nops,
                                   &(IrAttrs){.text = text}, &res_ty, 1);
    return ins && ins->result_count == 1 ? ins->results[0] : NULL;
}

static IrValue *utf8_emit_extract1(IrInst *before, IrValue *agg, const Dcl *field) {
    IrInst *ins = ir_insert_before(before, IR_STRUCT_EXTRACT_OP, &agg, 1,
                                   &(IrAttrs){.decl = field}, NULL, 0);
    return ins && ins->result_count == 1 ? ins->results[0] : NULL;
}

static IrValue *utf8_emit_wrap1(IrInst *before, const Ty *struct_ty, IrValue *val) {
    IrInst *ins = ir_insert_before(before, IR_STRUCT_OP, &val, 1,
                                   &(IrAttrs){.ty = struct_ty}, NULL, 0);
    return ins && ins->result_count == 1 ? ins->results[0] : NULL;
}

typedef enum Utf8IntOpKind {
    UTF8_IOP_NONE = 0,
    UTF8_IOP_ADD_WRAP, UTF8_IOP_SUB_WRAP, UTF8_IOP_MUL_WRAP,
    UTF8_IOP_AND, UTF8_IOP_OR, UTF8_IOP_XOR,
    UTF8_IOP_SHL_WRAP, UTF8_IOP_SHR_WRAP,
    UTF8_IOP_EQ, UTF8_IOP_NE, UTF8_IOP_LT, UTF8_IOP_LE, UTF8_IOP_GT, UTF8_IOP_GE,
} Utf8IntOpKind;

typedef struct Utf8IntOpSpec {
    const char *code;
    Utf8IntOpKind kind;
    bool returns_bool;
    bool is_compound;
} Utf8IntOpSpec;

static bool utf8_match_std_int_symbol(const char *sym, bool want_compound,
                                      Utf8IntOpKind *kind_out, bool *returns_bool_out) {
    static const char *const k_prefixes[] = {
        "$sSi", "$sSu",
        "$ss4Int8V", "$ss5UInt8V",
        "$ss5Int16V", "$ss6UInt16V",
        "$ss5Int32V", "$ss6UInt32V",
        "$ss5Int64V", "$ss6UInt64V",
    };
    const char *rest = NULL;
    bool is_i = false, is_u = false;
    for (size_t k = 0; k < sizeof(k_prefixes) / sizeof(k_prefixes[0]); k++) {
        size_t n = strlen(k_prefixes[k]);
        if (strncmp(sym, k_prefixes[k], n) == 0) {
            rest = sym + n;
            is_i = (k == 0);
            is_u = (k == 1);
            break;
        }
    }
    if (!rest) return false;

    static const Utf8IntOpSpec k_ops[] = {
        {"2apoiy",   UTF8_IOP_ADD_WRAP, false, false},
        {"2asoiy",   UTF8_IOP_SUB_WRAP, false, false},
        {"2amoiy",   UTF8_IOP_MUL_WRAP, false, false},
        {"1aoiy",    UTF8_IOP_AND,      false, false},
        {"1ooiy",    UTF8_IOP_OR,       false, false},
        {"1xoiy",    UTF8_IOP_XOR,      false, false},
        {"3alloiy",  UTF8_IOP_SHL_WRAP, false, false},
        {"3aggoiy",  UTF8_IOP_SHR_WRAP, false, false},
        {"2eeoiy",   UTF8_IOP_EQ,       true,  false},
        {"2neoiy",   UTF8_IOP_NE,       true,  false},
        {"1loiy",    UTF8_IOP_LT,       true,  false},
        {"2leoiy",   UTF8_IOP_LE,       true,  false},
        {"1goiy",    UTF8_IOP_GT,       true,  false},
        {"2geoiy",   UTF8_IOP_GE,       true,  false},
        {"3apeoiyy", UTF8_IOP_ADD_WRAP, false, true},
        {"3aseoiyy", UTF8_IOP_SUB_WRAP, false, true},
        {"3ameoiyy", UTF8_IOP_MUL_WRAP, false, true},
        {"2aeoiyy",  UTF8_IOP_AND,      false, true},
        {"2oeoiyy",  UTF8_IOP_OR,       false, true},
        {"2xeoiyy",  UTF8_IOP_XOR,      false, true},
    };
    for (size_t k = 0; k < sizeof(k_ops) / sizeof(k_ops[0]); k++) {
        const Utf8IntOpSpec *op = &k_ops[k];
        if (op->is_compound != want_compound) continue;
        size_t clen = strlen(op->code);
        if (strncmp(rest, op->code, clen) != 0) continue;
        const char *suf = rest + clen;
        bool ok_suf = false;
        if (op->is_compound) {
            if (is_i) ok_suf = (strcmp(suf, "Siz_SitFZ") == 0);
            else if (is_u) ok_suf = (strcmp(suf, "Suz_SutFZ") == 0);
            else ok_suf = (strcmp(suf, "ABz_ABtFZ") == 0);
        } else if (op->returns_bool) {
            if (is_i) ok_suf = (strcmp(suf, "SbSi_SitFZ") == 0);
            else if (is_u) ok_suf = (strcmp(suf, "SbSu_SutFZ") == 0);
            else ok_suf = (strcmp(suf, "SbAB_ABtFZ") == 0);
        } else {
            if (is_i) ok_suf = (strcmp(suf, "S2i_SitFZ") == 0);
            else if (is_u) ok_suf = (strcmp(suf, "S2u_SutFZ") == 0);
            else ok_suf = (strcmp(suf, "A2B_ABtFZ") == 0);
        }
        if (ok_suf) {
            *kind_out = op->kind;
            *returns_bool_out = op->returns_bool;
            return true;
        }
    }
    return false;
}

static bool utf8_match_fixed_width_ext_compound(const char *sym, Utf8IntOpKind *kind_out) {
    if (strcmp(sym, "$ss17FixedWidthIntegerPsE3apeoiyyxz_xtFZ") == 0) {
        *kind_out = UTF8_IOP_ADD_WRAP;
        return true;
    }
    if (strcmp(sym, "$ss17FixedWidthIntegerPsE3aseoiyyxz_xtFZ") == 0) {
        *kind_out = UTF8_IOP_SUB_WRAP;
        return true;
    }
    if (strcmp(sym, "$ss17FixedWidthIntegerPsE3ameoiyyxz_xtFZ") == 0) {
        *kind_out = UTF8_IOP_MUL_WRAP;
        return true;
    }
    return false;
}

static bool utf8_is_builtin_int_lit_symbol(const char *sym) {
    static const char *const k_lits[] = {
        "$sSi22_builtinIntegerLiteralSiBI_tcfC",
        "$sSu22_builtinIntegerLiteralSuBI_tcfC",
        "$ss4Int8V22_builtinIntegerLiteralABBI_tcfC",
        "$ss5UInt8V22_builtinIntegerLiteralABBI_tcfC",
        "$ss5Int16V22_builtinIntegerLiteralABBI_tcfC",
        "$ss6UInt16V22_builtinIntegerLiteralABBI_tcfC",
        "$ss5Int32V22_builtinIntegerLiteralABBI_tcfC",
        "$ss6UInt32V22_builtinIntegerLiteralABBI_tcfC",
        "$ss5Int64V22_builtinIntegerLiteralABBI_tcfC",
        "$ss6UInt64V22_builtinIntegerLiteralABBI_tcfC",
    };
    for (size_t k = 0; k < sizeof(k_lits) / sizeof(k_lits[0]); k++) {
        if (strcmp(sym, k_lits[k]) == 0) return true;
    }
    return false;
}

static bool utf8_is_bitpattern_symbol(const char *sym) {
    static const char *const k_bp[] = {
        "$ss5UInt8V10bitPatternABs4Int8V_tcfC",
        "$ss4Int8V10bitPatternABs5UInt8V_tcfC",
        "$ss6UInt16V10bitPatternABs5Int16V_tcfC",
        "$ss5Int16V10bitPatternABs6UInt16V_tcfC",
        "$ss6UInt32V10bitPatternABs5Int32V_tcfC",
        "$ss5Int32V10bitPatternABs6UInt32V_tcfC",
        "$ss6UInt64V10bitPatternABs5Int64V_tcfC",
        "$ss5Int64V10bitPatternABs6UInt64V_tcfC",
        "$sSu10bitPatternSuSi_tcfC",
        "$sSi10bitPatternSiSu_tcfC",
    };
    for (size_t k = 0; k < sizeof(k_bp) / sizeof(k_bp[0]); k++) {
        if (strcmp(sym, k_bp[k]) == 0) return true;
    }
    return false;
}

static const char *utf8_int_op_stem(Utf8IntOpKind kind, bool is_signed) {
    switch (kind) {
    case UTF8_IOP_ADD_WRAP: return "add";
    case UTF8_IOP_SUB_WRAP: return "sub";
    case UTF8_IOP_MUL_WRAP: return "mul";
    case UTF8_IOP_AND:      return "and";
    case UTF8_IOP_OR:       return "or";
    case UTF8_IOP_XOR:      return "xor";
    case UTF8_IOP_SHL_WRAP: return "shl";
    case UTF8_IOP_SHR_WRAP: return is_signed ? "ashr" : "lshr";
    case UTF8_IOP_EQ:       return "cmp_eq";
    case UTF8_IOP_NE:       return "cmp_ne";
    case UTF8_IOP_LT:       return is_signed ? "cmp_slt" : "cmp_ult";
    case UTF8_IOP_LE:       return is_signed ? "cmp_sle" : "cmp_ule";
    case UTF8_IOP_GT:       return is_signed ? "cmp_sgt" : "cmp_ugt";
    case UTF8_IOP_GE:       return is_signed ? "cmp_sge" : "cmp_uge";
    default:                return NULL;
    }
}

static void utf8_replace_one(IrFunc *f, Arena *arena, IrValue *from, IrValue *to) {
    if (!from || !to || from == to || !f->value_count || from->id >= f->value_count) return;
    IrValue **by = ONE_NEW_N(arena, IrValue *, f->value_count);
    by[from->id] = to;
    ir_replace_uses(f, by);
}

static bool lower_narrow_int_calls(IrModule *m, IrFunc *f, Arena *arena) {
    if (!m->cx || !m->cx->options || m->cx->options->optimize == ONE_LEVEL_NONE) return false;
    bool any = false;
    const Ty *i1_ty = ty_builtin(m->cx, "Int1");
    InstVec dead = {0};

    for (uint32_t bi = 0; bi < f->blocks.count; bi++) {
        IrBlock *bb = f->blocks.items[bi];
        for (IrInst *i = bb->first; i; i = i->next) {
            if (i->op != IR_APPLY_OP || i->operand_count < 3) continue;
            uint32_t own = ir_own_operands(i);
            if (own != i->operand_count) continue;
            IrValue *callee = i->operands[0];
            if (!callee || !callee->def) continue;
            const IrInst *cdef = callee->def;

            /* Case 0: Concrete fixed-width Swift int init(_builtinIntegerLiteral:) -> literal */
            if (cdef->op == IR_FUNCTION_REF_OP && cdef->at.func && cdef->at.func->symbol &&
                i->result_count == 1 && own == 3 &&
                utf8_is_builtin_int_lit_symbol(cdef->at.func->symbol)) {
                IrValue *lit_arg = i->operands[1], *res = i->results[0];
                uint64_t val = 0;
                if (lit_arg->is_addr || res->is_addr || res->own != IR_NONE ||
                    !get_int_lit(lit_arg, &val))
                    continue;
                uint32_t bits = 0;
                bool is_signed = false;
                const char *bn = NULL;
                if (!utf8_std_int_info(res->ty, &bits, &is_signed, &bn)) continue;
                const Ty *bi_ty = ty_builtin(m->cx, bn);
                const Dcl *rf = NULL;
                if (!utf8_single_builtin_field(m, f, res->ty, bi_ty, &rf)) continue;
                IrValue *cv = utf8_emit_int_const(f, i, bi_ty, bits, val);
                IrValue *wrapped = cv ? utf8_emit_wrap1(i, res->ty, cv) : NULL;
                if (!wrapped) continue;
                utf8_replace_one(f, arena, res, wrapped);
                *ONE_PUSH(arena, &dead) = i;
                any = true;
                continue;
            }

            /* Case 0b: FixedWidthInteger protocol extension compound ops (&+=, &-=, &*=) */
            if (cdef->op == IR_FUNCTION_REF_OP && cdef->at.func && cdef->at.func->symbol &&
                i->result_count == 0 && own >= 4) {
                Utf8IntOpKind ext_kind = UTF8_IOP_NONE;
                if (utf8_match_fixed_width_ext_compound(cdef->at.func->symbol, &ext_kind)) {
                    IrValue *inout_a = i->operands[1], *rhs = i->operands[2];
                    if (!inout_a->is_addr || inout_a->ty != rhs->ty) continue;
                    uint32_t bits = 0;
                    bool is_signed = false;
                    const char *bn = NULL;
                    if (!utf8_std_int_info(inout_a->ty, &bits, &is_signed, &bn)) continue;
                    const Ty *bi_ty = ty_builtin(m->cx, bn);
                    const Dcl *af = NULL;
                    if (!utf8_single_builtin_field(m, f, inout_a->ty, bi_ty, &af)) continue;
                    const char *stem = utf8_int_op_stem(ext_kind, is_signed);
                    if (!stem) continue;
                    IrInst *la = ir_insert_before(i, IR_LOAD_OP, &inout_a, 1,
                                                  &(IrAttrs){.flags = IR_F_TRIVIAL}, NULL, 0);
                    if (!la || la->result_count != 1) continue;
                    IrValue *rhs_val = rhs;
                    if (rhs->is_addr) {
                        IrInst *lb = ir_insert_before(i, IR_LOAD_OP, &rhs, 1,
                                                      &(IrAttrs){.flags = IR_F_TRIVIAL}, NULL, 0);
                        if (!lb || lb->result_count != 1) continue;
                        rhs_val = lb->results[0];
                    } else if (rhs->own != IR_NONE) {
                        continue;
                    }
                    IrValue *av = utf8_emit_extract1(i, la->results[0], af);
                    IrValue *bv = av ? utf8_emit_extract1(i, rhs_val, af) : NULL;
                    if (!bv) continue;
                    char bname[48];
                    snprintf(bname, sizeof bname, "%s_%s", stem, bn);
                    IrValue *ops[2] = {av, bv};
                    IrValue *rv = utf8_emit_bi1(f, i, bname, ops, 2, bi_ty);
                    IrValue *wrapped = rv ? utf8_emit_wrap1(i, inout_a->ty, rv) : NULL;
                    if (!wrapped) continue;
                    IrValue *sops[2] = {wrapped, inout_a};
                    (void)ir_insert_before(i, IR_STORE_OP, sops, 2,
                                           &(IrAttrs){.flags = IR_F_TRIVIAL}, NULL, 0);
                    *ONE_PUSH(arena, &dead) = i;
                    any = true;
                    continue;
                }
            }

            /* Case 1: FixedWidthInteger.init(truncatingIfNeeded:) -> trunc/sext/zext/id */
            if (cdef->op == IR_FUNCTION_REF_OP && cdef->at.func && cdef->at.func->symbol &&
                i->result_count == 0 && own == 4 &&
                strcmp(cdef->at.func->symbol,
                       "$ss17FixedWidthIntegerPsE18truncatingIfNeededxqd___tcSzRd__lufC") == 0) {
                IrValue *out_a = i->operands[1], *src_a = i->operands[2];
                if (!out_a->is_addr || !src_a->is_addr) continue;
                uint32_t db = 0, sb = 0;
                bool ds = false, ss = false;
                const char *dbn = NULL, *sbn = NULL;
                if (!utf8_std_int_info(out_a->ty, &db, &ds, &dbn) ||
                    !utf8_std_int_info(src_a->ty, &sb, &ss, &sbn))
                    continue;
                const Ty *dbi = ty_builtin(m->cx, dbn);
                const Ty *sbi = ty_builtin(m->cx, sbn);
                const Dcl *df = NULL, *sf = NULL;
                if (!utf8_single_builtin_field(m, f, out_a->ty, dbi, &df) ||
                    !utf8_single_builtin_field(m, f, src_a->ty, sbi, &sf))
                    continue;
                IrInst *lv = ir_insert_before(i, IR_LOAD_OP, &src_a, 1,
                                              &(IrAttrs){.flags = IR_F_TRIVIAL}, NULL, 0);
                if (!lv || lv->result_count != 1) continue;
                IrValue *sv = utf8_emit_extract1(i, lv->results[0], sf);
                if (!sv) continue;
                IrValue *dv = sv;
                if (db != sb) {
                    const char *stem = (db < sb) ? "trunc" : (ss ? "sext" : "zext");
                    char bname[48];
                    snprintf(bname, sizeof bname, "%s_%s_%s", stem, sbn, dbn);
                    dv = utf8_emit_bi1(f, i, bname, &sv, 1, dbi);
                    if (!dv) continue;
                }
                IrValue *wrapped = utf8_emit_wrap1(i, out_a->ty, dv);
                if (!wrapped) continue;
                IrValue *sops[2] = {wrapped, out_a};
                (void)ir_insert_before(i, IR_STORE_OP, sops, 2,
                                       &(IrAttrs){.flags = IR_F_TRIVIAL}, NULL, 0);
                *ONE_PUSH(arena, &dead) = i;
                any = true;
                continue;
            }

            /* Case 2: Concrete init(bitPattern:) -> extract + wrap (zero-cost) */
            if (cdef->op == IR_FUNCTION_REF_OP && cdef->at.func && cdef->at.func->symbol &&
                i->result_count == 1 && own == 3 &&
                utf8_is_bitpattern_symbol(cdef->at.func->symbol)) {
                IrValue *arg = i->operands[1], *res = i->results[0];
                if (arg->is_addr || res->is_addr || arg->own != IR_NONE || res->own != IR_NONE)
                    continue;
                uint32_t db = 0, sb = 0;
                bool ds = false, ss = false;
                const char *dbn = NULL, *sbn = NULL;
                if (!utf8_std_int_info(res->ty, &db, &ds, &dbn) ||
                    !utf8_std_int_info(arg->ty, &sb, &ss, &sbn) || db != sb)
                    continue;
                const Ty *bi_ty = ty_builtin(m->cx, sbn);
                const Dcl *df = NULL, *sf = NULL;
                if (!utf8_single_builtin_field(m, f, res->ty, bi_ty, &df) ||
                    !utf8_single_builtin_field(m, f, arg->ty, bi_ty, &sf))
                    continue;
                IrValue *sv = utf8_emit_extract1(i, arg, sf);
                IrValue *wrapped = sv ? utf8_emit_wrap1(i, res->ty, sv) : NULL;
                if (!wrapped) continue;
                utf8_replace_one(f, arena, res, wrapped);
                *ONE_PUSH(arena, &dead) = i;
                any = true;
                continue;
            }

            /* Case 3: BinaryInteger.prefix ~ on concrete fixed-width Swift int -> xor -1 */
            if (cdef->op == IR_WITNESS_METHOD_OP && cdef->at.decl &&
                sv_same_cstr(cdef->at.decl->name, "~") &&
                i->result_count == 0 && own == 4) {
                IrValue *out_a = i->operands[1], *src_a = i->operands[2];
                if (!out_a->is_addr || !src_a->is_addr || out_a->ty != src_a->ty ||
                    cdef->at.ty != out_a->ty)
                    continue;
                uint32_t bits = 0;
                bool is_signed = false;
                const char *bn = NULL;
                if (!utf8_std_int_info(out_a->ty, &bits, &is_signed, &bn)) continue;
                const Ty *bi_ty = ty_builtin(m->cx, bn);
                const Dcl *fld = NULL;
                if (!utf8_single_builtin_field(m, f, out_a->ty, bi_ty, &fld)) continue;
                IrInst *lv = ir_insert_before(i, IR_LOAD_OP, &src_a, 1,
                                              &(IrAttrs){.flags = IR_F_TRIVIAL}, NULL, 0);
                if (!lv || lv->result_count != 1) continue;
                IrValue *sv = utf8_emit_extract1(i, lv->results[0], fld);
                IrValue *ones = sv ? utf8_emit_int_const(f, i, bi_ty, bits, utf8_width_mask(bits)) : NULL;
                if (!ones) continue;
                char bname[48];
                snprintf(bname, sizeof bname, "xor_%s", bn);
                IrValue *xops[2] = {sv, ones};
                IrValue *xv = utf8_emit_bi1(f, i, bname, xops, 2, bi_ty);
                IrValue *wrapped = xv ? utf8_emit_wrap1(i, out_a->ty, xv) : NULL;
                if (!wrapped) continue;
                IrValue *sops[2] = {wrapped, out_a};
                (void)ir_insert_before(i, IR_STORE_OP, sops, 2,
                                       &(IrAttrs){.flags = IR_F_TRIVIAL}, NULL, 0);
                *ONE_PUSH(arena, &dead) = i;
                any = true;
                continue;
            }

            /* Case 4: Direct & compound fixed-width Swift int operators */
            if (cdef->op == IR_FUNCTION_REF_OP && cdef->at.func && cdef->at.func->symbol && own == 4) {
                const char *sym = cdef->at.func->symbol;
                Utf8IntOpKind kind = UTF8_IOP_NONE;
                bool returns_bool = false;
                if (i->result_count == 1 &&
                    utf8_match_std_int_symbol(sym, false, &kind, &returns_bool)) {
                    IrValue *a = i->operands[1], *b = i->operands[2], *res = i->results[0];
                    if (a->is_addr || b->is_addr || res->is_addr ||
                        a->own != IR_NONE || b->own != IR_NONE || res->own != IR_NONE ||
                        a->ty != b->ty)
                        continue;
                    uint32_t bits = 0;
                    bool is_signed = false;
                    const char *bn = NULL;
                    if (!utf8_std_int_info(a->ty, &bits, &is_signed, &bn)) continue;
                    const Ty *bi_ty = ty_builtin(m->cx, bn);
                    const Ty *res_bi = returns_bool ? i1_ty : bi_ty;
                    const Dcl *af = NULL, *rf = NULL;
                    if (!utf8_single_builtin_field(m, f, a->ty, bi_ty, &af) ||
                        !utf8_single_builtin_field(m, f, res->ty, res_bi, &rf))
                        continue;
                    const char *stem = utf8_int_op_stem(kind, is_signed);
                    if (!stem) continue;
                    IrValue *av = utf8_emit_extract1(i, a, af);
                    IrValue *bv = av ? utf8_emit_extract1(i, b, af) : NULL;
                    if (!bv) continue;
                    if (kind == UTF8_IOP_SHL_WRAP || kind == UTF8_IOP_SHR_WRAP) {
                        char mname[48];
                        snprintf(mname, sizeof mname, "and_%s", bn);
                        IrValue *mc = utf8_emit_int_const(f, i, bi_ty, bits, (uint64_t)(bits - 1u));
                        IrValue *mops[2] = {bv, mc};
                        bv = mc ? utf8_emit_bi1(f, i, mname, mops, 2, bi_ty) : NULL;
                        if (!bv) continue;
                    }
                    char bname[48];
                    snprintf(bname, sizeof bname, "%s_%s", stem, bn);
                    IrValue *ops[2] = {av, bv};
                    IrValue *rv = utf8_emit_bi1(f, i, bname, ops, 2, res_bi);
                    IrValue *wrapped = rv ? utf8_emit_wrap1(i, res->ty, rv) : NULL;
                    if (!wrapped) continue;
                    utf8_replace_one(f, arena, res, wrapped);
                    *ONE_PUSH(arena, &dead) = i;
                    any = true;
                    continue;
                }
                if (i->result_count == 0 &&
                    utf8_match_std_int_symbol(sym, true, &kind, &returns_bool)) {
                    IrValue *inout_a = i->operands[1], *b = i->operands[2];
                    if (!inout_a->is_addr || b->is_addr || b->own != IR_NONE ||
                        inout_a->ty != b->ty)
                        continue;
                    uint32_t bits = 0;
                    bool is_signed = false;
                    const char *bn = NULL;
                    if (!utf8_std_int_info(b->ty, &bits, &is_signed, &bn)) continue;
                    const Ty *bi_ty = ty_builtin(m->cx, bn);
                    const Dcl *af = NULL;
                    if (!utf8_single_builtin_field(m, f, b->ty, bi_ty, &af)) continue;
                    const char *stem = utf8_int_op_stem(kind, is_signed);
                    if (!stem) continue;
                    IrInst *lv = ir_insert_before(i, IR_LOAD_OP, &inout_a, 1,
                                                  &(IrAttrs){.flags = IR_F_TRIVIAL}, NULL, 0);
                    if (!lv || lv->result_count != 1) continue;
                    IrValue *av = utf8_emit_extract1(i, lv->results[0], af);
                    IrValue *bv = av ? utf8_emit_extract1(i, b, af) : NULL;
                    if (!bv) continue;
                    char bname[48];
                    snprintf(bname, sizeof bname, "%s_%s", stem, bn);
                    IrValue *ops[2] = {av, bv};
                    IrValue *rv = utf8_emit_bi1(f, i, bname, ops, 2, bi_ty);
                    IrValue *wrapped = rv ? utf8_emit_wrap1(i, b->ty, rv) : NULL;
                    if (!wrapped) continue;
                    IrValue *sops[2] = {wrapped, inout_a};
                    (void)ir_insert_before(i, IR_STORE_OP, sops, 2,
                                           &(IrAttrs){.flags = IR_F_TRIVIAL}, NULL, 0);
                    *ONE_PUSH(arena, &dead) = i;
                    any = true;
                    continue;
                }
            }
        }
    }

    for (uint32_t k = 0; k < dead.count; k++) {
        if (dead.items[k]->block) ir_remove(dead.items[k]);
    }
    return any;
}

/* ---- General Array.subscript.modify read-modify-write fast-path ---- */

typedef struct Utf8ArrChain {
    const Dcl *buffer_field;
    const Dcl *storage_field;
    const Dcl *raw_field;
    const Dcl *int_value_field;
} Utf8ArrChain;

static const Dcl *utf8_find_field(OneCx *cx, const Ty *struct_ty, const char *name) {
    if (!struct_ty || !ty_is(struct_ty, TY_NOMINAL)) return NULL;
    const Dcl *d = ty_decl(struct_ty);
    if (!d || d->kind != DCL_STRUCT) return NULL;
    DclList fields;
    if (!dcl_fields(cx, d, &fields)) return NULL;
    for (uint32_t k = 0; k < fields.count; k++) {
        if (sv_same_cstr(fields.items[k]->name, name)) return fields.items[k];
    }
    return NULL;
}

static bool utf8_resolve_arr_chain_ex(OneCx *cx, const GenSig *gens, const Ty *arr_ty,
                                      const Ty *idx_ty, const Ty *elem_ty,
                                      bool require_trivial_elem, Utf8ArrChain *ch) {
    if (!arr_ty || !ty_is(arr_ty, TY_NOMINAL)) return false;
    const Dcl *ad = ty_decl(arr_ty);
    if (!ad || ad->kind != DCL_STRUCT || !ad->parent ||
        !sv_same_cstr(ad->parent->name, "Swift") || !sv_same_cstr(ad->name, "Array"))
        return false;
    const Dcl *bf = utf8_find_field(cx, arr_ty, "_buffer");
    if (!bf) return false;
    const Ty *buf_ty = ty_of_member(cx, arr_ty, bf, gens);
    const Dcl *sf = utf8_find_field(cx, buf_ty, "_storage");
    if (!sf) return false;
    const Ty *stor_ty = ty_of_member(cx, buf_ty, sf, gens);
    const Dcl *rf = utf8_find_field(cx, stor_ty, "rawValue");
    if (!rf) return false;
    const Dcl *ivf = NULL;
    if (idx_ty) {
        const Ty *i64_ty = ty_builtin(cx, "Int64");
        ivf = utf8_find_field(cx, idx_ty, "_value");
        if (!ivf || ty_of_member(cx, idx_ty, ivf, gens) != i64_ty) return false;
    }
    if (require_trivial_elem) {
        TlClass ec = tl_class(cx, elem_ty, gens);
        if (!ec.known || !ec.trivial) return false;
    }
    ch->buffer_field = bf;
    ch->storage_field = sf;
    ch->raw_field = rf;
    ch->int_value_field = ivf;
    return true;
}

static bool utf8_resolve_arr_chain(OneCx *cx, const GenSig *gens, const Ty *arr_ty,
                                   const Ty *idx_ty, const Ty *elem_ty, Utf8ArrChain *ch) {
    return utf8_resolve_arr_chain_ex(cx, gens, arr_ty, idx_ty, elem_ty, true, ch);
}

static bool utf8_is_pure_rmw_mid_op(const IrInst *ci) {
    switch (ci->op) {
    case IR_STRUCT_OP:
    case IR_STRUCT_EXTRACT_OP:
    case IR_INTEGER_LITERAL_OP:
    case IR_COPY_VALUE_OP:
    case IR_MOVE_VALUE_OP:
        return true;
    case IR_BUILTIN_OP:
        return is_pure_inline_builtin(ci);
    default:
        return false;
    }
}

static bool utf8_is_modify_callee(const IrValue *cv) {
    return cv && cv->def && cv->def->op == IR_FUNCTION_REF_OP &&
           cv->def->at.func && cv->def->at.func->symbol &&
           strcmp(cv->def->at.func->symbol, "$sSayxSiciM") == 0;
}

static bool utf8_match_rmw_modify(const IrInst *begin_inst, const IrFunc *f,
                                  IrInst **load_out, IrInst **store_out, IrInst **end_out,
                                  InstVec *mids, Arena *arena) {
    if (!begin_inst || begin_inst->op != IR_BEGIN_APPLY_OP ||
        begin_inst->operand_count != 3 || begin_inst->result_count != 2)
        return false;
    if (!utf8_is_modify_callee(begin_inst->operands[0])) return false;
    IrValue *idx_val = begin_inst->operands[1];
    IrValue *arr_addr = begin_inst->operands[2];
    IrValue *elem_addr = begin_inst->results[0];
    IrValue *token = begin_inst->results[1];
    if (idx_val->is_addr || idx_val->own != IR_NONE || !arr_addr->is_addr) return false;
    if (!is_swift_int_ty(idx_val->ty)) return false;
    if (!elem_addr->is_addr || token->uses != 1) return false;

    IrInst *ld = begin_inst->next;
    if (!ld || ld->op != IR_LOAD_OP || ld->operand_count != 1 || ld->result_count != 1 ||
        ld->operands[0] != elem_addr || !(ld->at.flags & IR_F_TRIVIAL) ||
        ld->results[0]->own != IR_NONE)
        return false;

    mids->count = 0;
    IrInst *cur = ld->next;
    uint32_t steps = 0;
    IrInst *st = NULL;
    while (cur && steps < 12u) {
        if (cur->op == IR_STORE_OP) {
            if (cur->operand_count != 2 || cur->operands[1] != elem_addr ||
                cur->operands[0] == elem_addr || cur->operands[0]->own != IR_NONE ||
                cur->operands[0]->ty != elem_addr->ty || !(cur->at.flags & IR_F_TRIVIAL))
                return false;
            st = cur;
            break;
        }
        if (!utf8_is_pure_rmw_mid_op(cur)) return false;
        for (uint32_t n = 0; n < cur->operand_count; n++) {
            if (cur->operands[n] == elem_addr || cur->operands[n] == token) return false;
        }
        for (uint32_t r = 0; r < cur->result_count; r++) {
            if (cur->results[r]->own != IR_NONE || cur->results[r]->is_addr) return false;
        }
        *ONE_PUSH(arena, mids) = cur;
        cur = cur->next;
        steps++;
    }
    if (!st) return false;
    IrInst *end_i = st->next;
    if (!end_i || end_i->op != IR_END_APPLY_OP || end_i->operand_count != 1 ||
        end_i->operands[0] != token || !end_i->next)
        return false;
    if (elem_addr->uses != 2u) return false;

    /* Ensure ld and mid results are only used within [ld..st]. */
    for (uint32_t bi = 0; bi < f->blocks.count; bi++) {
        for (const IrInst *it = f->blocks.items[bi]->first; it; it = it->next) {
            if (it == st) continue;
            bool in_mids = false;
            for (uint32_t mk = 0; mk < mids->count; mk++) {
                if (mids->items[mk] == it) { in_mids = true; break; }
            }
            if (in_mids) continue;
            for (uint32_t n = 0; n < it->operand_count; n++) {
                const IrValue *op = it->operands[n];
                if (op == ld->results[0]) return false;
                for (uint32_t mk = 0; mk < mids->count; mk++) {
                    for (uint32_t r = 0; r < mids->items[mk]->result_count; r++) {
                        if (op == mids->items[mk]->results[r]) return false;
                    }
                }
            }
        }
    }

    *load_out = ld;
    *store_out = st;
    *end_out = end_i;
    return true;
}

static void utf8_place_after(IrFunc *f, IrBlock *after, IrBlock *nb) {
    uint32_t pos = f->blocks.count;
    for (uint32_t k = 0; k < f->blocks.count; k++) {
        if (f->blocks.items[k] == nb) { pos = k; break; }
    }
    if (pos >= f->blocks.count) return;
    uint32_t target = f->blocks.count;
    for (uint32_t k = 0; k < f->blocks.count; k++) {
        if (f->blocks.items[k] == after) { target = k + 1u; break; }
    }
    if (target >= f->blocks.count || pos <= target) return;
    for (uint32_t k = pos; k > target; k--) f->blocks.items[k] = f->blocks.items[k - 1u];
    f->blocks.items[target] = nb;
}

static IrBlock *utf8_split_block(IrB *b, IrBlock *bb, IrInst *first_moved) {
    IrBlock *nb = irb_block(b);
    IrInst *prev = first_moved->prev;
    if (prev) prev->next = NULL;
    else bb->first = NULL;
    IrInst *old_last = bb->last;
    bb->last = prev;
    first_moved->prev = NULL;
    nb->first = first_moved;
    nb->last = old_last;
    ir_opt_set_tail_block(first_moved, nb);
    return nb;
}

static void utf8_detach(IrInst *i) {
    IrBlock *bb = i->block;
    if (!bb) return;
    if (i->prev) i->prev->next = i->next;
    else bb->first = i->next;
    if (i->next) i->next->prev = i->prev;
    else bb->last = i->prev;
    i->prev = i->next = NULL;
    i->block = NULL;
}

static void utf8_append(IrBlock *bb, IrInst *i) {
    ir_opt_set_block(i, bb);
    i->prev = bb->last;
    i->next = NULL;
    if (bb->last) bb->last->next = i;
    else bb->first = i;
    bb->last = i;
}

static bool utf8_is_rmw_slow_bb(const IrFunc *f, const IrBlock *bb, const IrValue *arr_addr) {
    for (uint32_t pi = 0; pi < f->blocks.count; pi++) {
        const IrBlock *p = f->blocks.items[pi];
        if (!p || !p->last || p->last->op != IR_COND_BR_OP || p->last->at.succ_count != 2)
            continue;
        if (p->last->at.succs[1].block != bb) continue;
        const IrValue *cv = p->last->operands[0];
        if (!cv || !cv->def || cv->def->op != IR_IS_UNIQUE_OP || cv->def->operand_count != 1)
            continue;
        const IrValue *cur = cv->def->operands[0];
        for (int d = 0; d < 4 && cur; d++) {
            if (cur == arr_addr) return true;
            if (cur->def && cur->def->op == IR_STRUCT_ELEMENT_ADDR_OP &&
                cur->def->operand_count == 1)
                cur = cur->def->operands[0];
            else break;
        }
    }
    return false;
}

static bool lower_array_modify_rmw(IrModule *m, IrFunc *f, Arena *arena) {
    if (!m->cx || !m->cx->options || m->cx->options->optimize != ONE_LEVEL_SPEED) return false;
    if (f->blocks.count + 4u > UTF8_OPT_MAX_BLOCKS) return false;
    const Ty *i64_ty = ty_builtin(m->cx, "Int64");
    const Ty *i1_ty = ty_builtin(m->cx, "Int1");
    const Ty *rp_ty = ty_builtin(m->cx, "RawPointer");
    if (!i64_ty || !i1_ty || !rp_ty) return false;

    bool changed = false;
    uint32_t rewrites = 0;
    uint32_t skip_cap = f->block_count + 64u;
    bool *skip_slow = ONE_NEW_N(arena, bool, skip_cap);
    for (uint32_t bi = 0; bi < f->blocks.count && rewrites < 8u; bi++) {
        IrBlock *bb = f->blocks.items[bi];
        if (!bb || (bb->id < skip_cap && skip_slow[bb->id])) continue;
        for (IrInst *i = bb->first; i && rewrites < 8u; ) {
            if (i->op != IR_BEGIN_APPLY_OP || !utf8_is_modify_callee(i->operands[0])) {
                i = i->next;
                continue;
            }
            if (f->blocks.count + 4u > UTF8_OPT_MAX_BLOCKS) break;
            InstVec mids = {0};
            IrInst *ld = NULL, *st = NULL, *end_i = NULL;
            if (!utf8_match_rmw_modify(i, f, &ld, &st, &end_i, &mids, arena)) {
                i = i->next;
                continue;
            }
            IrValue *idx_val = i->operands[1];
            IrValue *arr_addr = i->operands[2];
            if (utf8_is_rmw_slow_bb(f, bb, arr_addr)) {
                i = i->next;
                continue;
            }
            const Ty *elem_ty = i->results[0]->ty;
            Utf8ArrChain ch = {0};
            if (!utf8_resolve_arr_chain(m->cx, f->generics, arr_addr->ty, idx_val->ty, elem_ty, &ch)) {
                i = i->next;
                continue;
            }

            IrB b = {.m = m, .f = f, .block = bb, .loc = i->loc, .scope = i->scope, .implicit = true};
            IrBlock *cont_bb = utf8_split_block(&b, bb, end_i->next);
            IrBlock *uniq_bb = irb_block(&b);
            IrBlock *fast_bb = irb_block(&b);
            IrBlock *slow_bb = irb_block(&b);

            utf8_place_after(f, bb, uniq_bb);
            utf8_place_after(f, uniq_bb, fast_bb);
            utf8_place_after(f, fast_bb, cont_bb);

            utf8_detach(i);
            utf8_detach(ld);
            for (uint32_t mk = 0; mk < mids.count; mk++) utf8_detach(mids.items[mk]);
            utf8_detach(st);
            utf8_detach(end_i);

            /* Native check in bb. */
            irb_at(&b, bb);
            IrValue *buf_ad = irb_inst(&b, IR_STRUCT_ELEMENT_ADDR_OP, &arr_addr, 1,
                                       &(IrAttrs){.decl = ch.buffer_field}, NULL, 0)->results[0];
            IrValue *sto_ad = irb_inst(&b, IR_STRUCT_ELEMENT_ADDR_OP, &buf_ad, 1,
                                       &(IrAttrs){.decl = ch.storage_field}, NULL, 0)->results[0];
            IrValue *raw_ad = irb_inst(&b, IR_STRUCT_ELEMENT_ADDR_OP, &sto_ad, 1,
                                       &(IrAttrs){.decl = ch.raw_field}, NULL, 0)->results[0];
            IrValue *raw_rp = irb_inst(&b, IR_ADDRESS_TO_POINTER_OP, &raw_ad, 1, NULL, NULL, 0)->results[0];
            IrValue *bits_ad = irb_inst(&b, IR_POINTER_TO_ADDRESS_OP, &raw_rp, 1,
                                        &(IrAttrs){.ty = i64_ty}, NULL, 0)->results[0];
            IrValue *bits = irb_inst(&b, IR_LOAD_OP, &bits_ad, 1,
                                     &(IrAttrs){.flags = IR_F_TRIVIAL}, NULL, 0)->results[0];
            IrValue *idx_w = irb_inst(&b, IR_STRUCT_EXTRACT_OP, &idx_val, 1,
                                      &(IrAttrs){.decl = ch.int_value_field}, NULL, 0)->results[0];
            IrValue *zero = irb_int(&b, i64_ty, 0);
            IrValue *tag_m = irb_int(&b, i64_ty, (int64_t)UINT64_C(0xC000000000000001));
            IrValue *masked = irb_inst(&b, IR_BUILTIN_OP, (IrValue *const[]){bits, tag_m}, 2,
                                       &(IrAttrs){.text = sv_from_cstr("and_Int64")}, &i64_ty, 1)->results[0];
            IrValue *is_tag = irb_inst(&b, IR_BUILTIN_OP, (IrValue *const[]){masked, zero}, 2,
                                       &(IrAttrs){.text = sv_from_cstr("cmp_ne_Int64")}, &i1_ty, 1)->results[0];
            IrValue *is_nil = irb_inst(&b, IR_BUILTIN_OP, (IrValue *const[]){bits, zero}, 2,
                                       &(IrAttrs){.text = sv_from_cstr("cmp_eq_Int64")}, &i1_ty, 1)->results[0];
            IrValue *nonnat = irb_inst(&b, IR_BUILTIN_OP, (IrValue *const[]){is_tag, is_nil}, 2,
                                       &(IrAttrs){.text = sv_from_cstr("or_Int1")}, &i1_ty, 1)->results[0];
            irb_cond_br(&b, nonnat, slow_bb, uniq_bb);

            /* Uniqueness check in uniq_bb. */
            irb_at(&b, uniq_bb);
            IrValue *is_u = irb_inst(&b, IR_IS_UNIQUE_OP, &raw_ad, 1, NULL, NULL, 0)->results[0];
            irb_cond_br(&b, is_u, fast_bb, slow_bb);

            /* Fast path in fast_bb: direct bounds-checked RMW on element pointer. */
            irb_at(&b, fast_bb);
            IrValue *ptr_m = irb_int(&b, i64_ty, (int64_t)UINT64_C(0x0FFFFFFFFFFFFFF8));
            IrValue *ptr_i = irb_inst(&b, IR_BUILTIN_OP, (IrValue *const[]){bits, ptr_m}, 2,
                                      &(IrAttrs){.text = sv_from_cstr("and_Int64")}, &i64_ty, 1)->results[0];
            IrValue *base_p = irb_inst(&b, IR_BUILTIN_OP, &ptr_i, 1,
                                       &(IrAttrs){.text = sv_from_cstr("inttoptr_RawPointer")},
                                       &rp_ty, 1)->results[0];
            IrValue *off16 = irb_int(&b, i64_ty, 16);
            IrValue *cnt_rp = irb_inst(&b, IR_INDEX_RAW_POINTER_OP, (IrValue *const[]){base_p, off16}, 2,
                                       NULL, NULL, 0)->results[0];
            IrValue *cnt_ad = irb_inst(&b, IR_POINTER_TO_ADDRESS_OP, &cnt_rp, 1,
                                       &(IrAttrs){.ty = i64_ty}, NULL, 0)->results[0];
            IrValue *cnt_v = irb_inst(&b, IR_LOAD_OP, &cnt_ad, 1,
                                      &(IrAttrs){.flags = IR_F_TRIVIAL}, NULL, 0)->results[0];
            IrValue *oob = irb_inst(&b, IR_BUILTIN_OP, (IrValue *const[]){idx_w, cnt_v}, 2,
                                    &(IrAttrs){.text = sv_from_cstr("cmp_uge_Int64")}, &i1_ty, 1)->results[0];
            (void)irb_inst(&b, IR_COND_FAIL_OP, &oob, 1,
                           &(IrAttrs){.text = sv_from_cstr("Index out of range")}, NULL, 0);
            IrValue *off32 = irb_int(&b, i64_ty, 32);
            IrValue *data_rp = irb_inst(&b, IR_INDEX_RAW_POINTER_OP, (IrValue *const[]){base_p, off32}, 2,
                                        NULL, NULL, 0)->results[0];
            IrValue *data_ad = irb_inst(&b, IR_POINTER_TO_ADDRESS_OP, &data_rp, 1,
                                        &(IrAttrs){.ty = elem_ty}, NULL, 0)->results[0];
            IrValue *elem_ad = irb_inst(&b, IR_INDEX_ADDR_OP, (IrValue *const[]){data_ad, idx_w}, 2,
                                        NULL, NULL, 0)->results[0];

            uint32_t vcap = f->value_count;
            IrValue **vmap = ONE_NEW_N(arena, IrValue *, vcap ? vcap : 1);
            IrValue *fast_old = irb_inst(&b, IR_LOAD_OP, &elem_ad, 1,
                                         &(IrAttrs){.flags = IR_F_TRIVIAL}, NULL, 0)->results[0];
            vmap[ld->results[0]->id] = fast_old;
            for (uint32_t mk = 0; mk < mids.count; mk++) {
                const IrInst *mi = mids.items[mk];
                IrValue **mops = mi->operand_count ? ONE_NEW_N(arena, IrValue *, mi->operand_count) : NULL;
                for (uint32_t n = 0; n < mi->operand_count; n++) {
                    IrValue *ov = mi->operands[n];
                    mops[n] = (ov->id < vcap && vmap[ov->id]) ? vmap[ov->id] : ov;
                }
                const Ty **rtypes = NULL;
                uint32_t rcount = 0;
                if (mi->op == IR_BUILTIN_OP && mi->result_count) {
                    rtypes = ONE_NEW_N(arena, const Ty *, mi->result_count);
                    for (uint32_t r = 0; r < mi->result_count; r++) rtypes[r] = mi->results[r]->ty;
                    rcount = mi->result_count;
                }
                IrInst *nmi = irb_inst(&b, mi->op, mops, mi->operand_count, &mi->at, rtypes, rcount);
                for (uint32_t r = 0; r < mi->result_count; r++) {
                    vmap[mi->results[r]->id] = nmi->results[r];
                }
            }
            IrValue *fast_new = (st->operands[0]->id < vcap && vmap[st->operands[0]->id])
                ? vmap[st->operands[0]->id] : st->operands[0];
            irb_store(&b, fast_new, elem_ad, IR_F_TRIVIAL);
            irb_br(&b, cont_bb, NULL, 0);

            /* Slow fallback path: original begin_apply / load / mids / store / end_apply. */
            if (slow_bb->id < skip_cap) skip_slow[slow_bb->id] = true;
            utf8_append(slow_bb, i);
            utf8_append(slow_bb, ld);
            for (uint32_t mk = 0; mk < mids.count; mk++) utf8_append(slow_bb, mids.items[mk]);
            utf8_append(slow_bb, st);
            utf8_append(slow_bb, end_i);
            irb_at(&b, slow_bb);
            irb_br(&b, cont_bb, NULL, 0);

            changed = true;
            rewrites++;
            break; /* cont_bb will be visited as the loop continues */
        }
    }
    if (changed) ir_preds(f);
    return changed;
}

/* ---- General zero-ARC native Array<T>.count / subscript.getter lowering ---- */

static bool utf8_is_array_count_callee(const IrValue *cv) {
    return cv && cv->def && cv->def->op == IR_FUNCTION_REF_OP &&
           cv->def->at.func && cv->def->at.func->symbol &&
           strcmp(cv->def->at.func->symbol, "$sSa5countSivg") == 0;
}

static bool utf8_is_array_get_callee(const IrValue *cv) {
    return cv && cv->def && cv->def->op == IR_FUNCTION_REF_OP &&
           cv->def->at.func && cv->def->at.func->symbol &&
           strcmp(cv->def->at.func->symbol, "$sSayxSicig") == 0;
}

static IrValue *utf8_unwrap_read_access(IrValue *addr) {
    while (addr && addr->def && addr->def->op == IR_BEGIN_ACCESS_OP &&
           addr->def->at.number == IR_ACCESS_READ && addr->def->operand_count == 1) {
        addr = addr->def->operands[0];
    }
    return addr;
}

static IrValue *utf8_unwrap_any_access(IrValue *addr) {
    while (addr && addr->def && addr->def->op == IR_BEGIN_ACCESS_OP &&
           addr->def->operand_count == 1) {
        addr = addr->def->operands[0];
    }
    return addr;
}

static bool utf8_is_stable_local_or_param_addr(const IrValue *addr) {
    if (!addr || !addr->is_addr) return false;
    uint32_t depth = 0;
    const IrValue *cur = addr;
    while (cur && depth < 8u) {
        if (!cur->def) return cur->is_addr; /* block param address (e.g. @inout self) */
        switch (cur->def->op) {
        case IR_ALLOC_STACK_OP:
            return true;
        case IR_STRUCT_ELEMENT_ADDR_OP:
        case IR_TUPLE_ELEMENT_ADDR_OP:
            if (cur->def->operand_count != 1) return false;
            cur = cur->def->operands[0];
            depth++;
            break;
        case IR_BEGIN_ACCESS_OP:
            /* Reject any remaining begin_access inside the parent chain so fast_bb/slow_bb
             * never use an access token after end_access. */
            return false;
        default:
            return false;
        }
    }
    return false;
}

static bool utf8_is_safe_read_mid(const IrInst *it) {
    switch (it->op) {
    case IR_END_ACCESS_OP:
    case IR_STRUCT_ELEMENT_ADDR_OP:
    case IR_TUPLE_ELEMENT_ADDR_OP:
    case IR_STRUCT_EXTRACT_OP:
    case IR_TUPLE_EXTRACT_OP:
    case IR_STRUCT_OP:
    case IR_TUPLE_OP:
    case IR_COPY_VALUE_OP:
    case IR_MOVE_VALUE_OP:
    case IR_BEGIN_BORROW_OP:
    case IR_END_BORROW_OP:
    case IR_FUNCTION_REF_OP:
    case IR_METATYPE_OP:
    case IR_INTEGER_LITERAL_OP:
    case IR_ALLOC_STACK_OP:
    case IR_DEBUG_VALUE_OP:
    case IR_DESTROY_VALUE_OP:
        return true;
    case IR_BEGIN_ACCESS_OP:
        return it->at.number == IR_ACCESS_READ;
    case IR_LOAD_OP:
        return (it->at.flags & IR_F_TRIVIAL) != 0;
    case IR_BUILTIN_OP:
        return is_pure_inline_builtin(it);
    default:
        return false;
    }
}

/* Trace an Array<T> operand back to a stable (root_addr, optional struct field)
 * within the same basic block with no intervening calls or writes. */
static bool utf8_trace_array_src(const IrInst *apply_i, IrValue *arr_v,
                                 IrValue **root_addr_out, const Dcl **field_out,
                                 IrInst **load_inst_out) {
    if (!apply_i || !arr_v || !apply_i->block) return false;
    IrValue *cur = arr_v;
    uint32_t hops = 0;
    while (cur && cur->def && hops < 6u) {
        if (cur->def->op == IR_COPY_VALUE_OP || cur->def->op == IR_MOVE_VALUE_OP ||
            cur->def->op == IR_BEGIN_BORROW_OP) {
            if (cur->def->operand_count != 1) return false;
            cur = cur->def->operands[0];
            hops++;
            continue;
        }
        break;
    }
    if (!cur || !cur->def || cur->def->block != apply_i->block) return false;

    IrValue *root_addr = NULL;
    const Dcl *fld = NULL;
    IrInst *ld = NULL;
    if (cur->def->op == IR_LOAD_OP && cur->def->operand_count == 1) {
        ld = cur->def;
        IrValue *la = utf8_unwrap_read_access(ld->operands[0]);
        if (la && la->def && la->def->op == IR_STRUCT_ELEMENT_ADDR_OP &&
            la->def->operand_count == 1 && la->def->at.decl) {
            IrValue *base = utf8_unwrap_read_access(la->def->operands[0]);
            if (base != la->def->operands[0]) {
                root_addr = base;
                fld = la->def->at.decl;
            } else {
                root_addr = la;
                fld = NULL;
            }
        } else {
            root_addr = la;
            fld = NULL;
        }
    } else if (cur->def->op == IR_STRUCT_EXTRACT_OP && cur->def->operand_count == 1) {
        IrValue *sv = cur->def->operands[0];
        if (!sv || !sv->def || sv->def->op != IR_LOAD_OP || sv->def->operand_count != 1 ||
            sv->def->block != apply_i->block)
            return false;
        ld = sv->def;
        root_addr = utf8_unwrap_read_access(ld->operands[0]);
        fld = cur->def->at.decl;
        if (!fld) return false;
    } else {
        return false;
    }

    if (!utf8_is_stable_local_or_param_addr(root_addr)) return false;
    if ((ld->at.flags & IR_F_TAKE) != 0) return false;

    /* Ensure no call/write between ld and apply_i (and root_addr is not defined inside a
     * begin_access that was already closed). */
    bool ok = false;
    for (const IrInst *it = ld->next; it; it = it->next) {
        if (it == apply_i) { ok = true; break; }
        if (!utf8_is_safe_read_mid(it)) return false;
    }
    if (!ok) return false;

    *root_addr_out = root_addr;
    *field_out = fld;
    *load_inst_out = ld;
    return true;
}

/* If arr_v is used solely by apply_i and one destroy_value in apply_i->block
 * after apply_i (with no intervening calls/writes), return that destroy_value. */
static IrInst *utf8_find_sole_local_destroy(const IrInst *apply_i, const IrValue *arr_v) {
    if (!arr_v || arr_v->own != IR_OWNED || arr_v->uses != 2u || !apply_i->block) return NULL;
    IrInst *dest = NULL;
    uint32_t steps = 0;
    for (IrInst *it = apply_i->next; it && steps < 10u; it = it->next, steps++) {
        if (it->op == IR_DESTROY_VALUE_OP && it->operand_count == 1 && it->operands[0] == arr_v) {
            dest = it;
            break;
        }
        if (it->op == IR_LOAD_OP && (it->at.flags & IR_F_TRIVIAL)) continue;
        if (it->op == IR_DEALLOC_STACK_OP || it->op == IR_END_ACCESS_OP ||
            it->op == IR_STRUCT_EXTRACT_OP || it->op == IR_STRUCT_OP)
            continue;
        return NULL;
    }
    return dest;
}

static void utf8_cleanup_dead_arr_chain(IrValue *start_v, IrInst *stop_block_guard) {
    (void)stop_block_guard;
    IrValue *cur = start_v;
    for (uint32_t depth = 0; depth < 6u && cur && cur->def && cur->def->block; depth++) {
        IrInst *def = cur->def;
        if (def->op == IR_COPY_VALUE_OP || def->op == IR_MOVE_VALUE_OP ||
            def->op == IR_STRUCT_EXTRACT_OP) {
            if (cur->uses != 0 || def->operand_count != 1) break;
            IrValue *next = def->operands[0];
            ir_remove(def);
            cur = next;
            continue;
        }
        if (def->op == IR_LOAD_OP && def->operand_count == 1 && def->result_count == 1) {
            IrValue *addr = def->operands[0];
            if (cur->uses == 0) {
                ir_remove(def);
                if (addr->def && addr->def->op == IR_STRUCT_ELEMENT_ADDR_OP && addr->uses == 0) {
                    IrValue *a2 = addr->def->operands[0];
                    ir_remove(addr->def);
                    addr = a2;
                }
                if (addr->def && addr->def->op == IR_BEGIN_ACCESS_OP && addr->uses == 1u &&
                    addr->def->block) {
                    for (IrInst *it = addr->def->next; it; it = it->next) {
                        if (it->op == IR_END_ACCESS_OP && it->operand_count == 1 &&
                            it->operands[0] == addr) {
                            ir_remove(it);
                            ir_remove(addr->def);
                            break;
                        }
                    }
                }
            } else if (cur->uses == 1u && def->block) {
                IrInst *dest = NULL;
                for (IrInst *it = def->next; it; it = it->next) {
                    if (it->op == IR_DESTROY_VALUE_OP && it->operand_count == 1 &&
                        it->operands[0] == cur) {
                        dest = it;
                        break;
                    }
                }
                if (dest) {
                    ir_remove(dest);
                    ir_remove(def);
                    if (addr->def && addr->def->op == IR_STRUCT_ELEMENT_ADDR_OP && addr->uses == 0) {
                        IrValue *a2 = addr->def->operands[0];
                        ir_remove(addr->def);
                        addr = a2;
                    }
                    if (addr->def && addr->def->op == IR_BEGIN_ACCESS_OP && addr->uses == 1u) {
                        for (IrInst *it = addr->def->next; it; it = it->next) {
                            if (it->op == IR_END_ACCESS_OP && it->operand_count == 1 &&
                                it->operands[0] == addr) {
                                ir_remove(it);
                                ir_remove(addr->def);
                                break;
                            }
                        }
                    }
                }
            }
            break;
        }
        break;
    }
}

static bool utf8_is_nonnat_builtin_or(const IrValue *v, IrValue **bits_out);

static bool utf8_is_lowered_slow_bb(const IrBlock *bb) {
    if (!bb || bb->preds.count != 1) return false;
    const IrBlock *p = bb->preds.items[0];
    if (!p || !p->last || p->last->op != IR_COND_BR_OP || p->last->at.succ_count != 2)
        return false;
    if (p->last->at.succs[0].block != bb) return false;
    if (p->last->at.flags & IR_F_IMPLICIT) {
        IrValue *bits = NULL;
        if (utf8_is_nonnat_builtin_or(p->last->operands[0], &bits)) return true;
        if (p->last->operands[0] && !p->last->operands[0]->def &&
            p->last->operands[0]->ty && is_builtin_i1(p->last->operands[0]->ty))
            return true; /* hoisted nonnat block param */
    }
    /* Also catch transitive slow_bb -> slow_bb (e.g. uniq/count guard). */
    return p->first && (p->first->at.flags & IR_F_IMPLICIT) &&
           (p->last->at.flags & IR_F_IMPLICIT) &&
           p->last->at.succs[1].block == bb;
}

static bool lower_struct_field_array_reads(IrModule *m, IrFunc *f, Arena *arena) {
    if (!m->cx || !m->cx->options || m->cx->options->optimize != ONE_LEVEL_SPEED) return false;
    const uint32_t max_blocks = 512u;
    if (f->blocks.count + 4u > max_blocks) return false;
    const Ty *i64_ty = ty_builtin(m->cx, "Int64");
    const Ty *i1_ty = ty_builtin(m->cx, "Int1");
    const Ty *rp_ty = ty_builtin(m->cx, "RawPointer");
    const Ty *int_ty = NULL;
    if (!i64_ty || !i1_ty || !rp_ty) return false;

    ir_preds(f);
    bool changed = false;
    uint32_t rewrites = 0;
    uint32_t skip_cap = f->block_count + 128u;
    bool *skip_slow = ONE_NEW_N(arena, bool, skip_cap);

    for (uint32_t bi = 0; bi < f->blocks.count && rewrites < 40u; bi++) {
        IrBlock *bb = f->blocks.items[bi];
        if (!bb || (bb->id < skip_cap && skip_slow[bb->id]) || utf8_is_lowered_slow_bb(bb))
            continue;
        for (IrInst *i = bb->first; i && rewrites < 40u; ) {
            if ((i->at.flags & IR_F_IMPLICIT) || i->op != IR_APPLY_OP || ir_own_operands(i) != i->operand_count) {
                i = i->next;
                continue;
            }
            bool is_count = (i->operand_count == 2 && i->result_count == 1 &&
                             utf8_is_array_count_callee(i->operands[0]));
            bool is_get = (!is_count && i->operand_count == 4 && i->result_count == 0 &&
                           utf8_is_array_get_callee(i->operands[0]));
            if (!is_count && !is_get) { i = i->next; continue; }
            if (f->blocks.count + 4u > max_blocks) break;

            IrValue *arr_v = is_count ? i->operands[1] : i->operands[3];
            IrValue *out_ad = is_get ? i->operands[1] : NULL;
            IrValue *idx_val = is_get ? i->operands[2] : NULL;
            if (!arr_v || arr_v->is_addr) { i = i->next; continue; }
            if (is_get && (!out_ad->is_addr || idx_val->is_addr || idx_val->own != IR_NONE ||
                           !is_swift_int_ty(idx_val->ty))) {
                i = i->next;
                continue;
            }
            if (is_count) {
                if (i->results[0]->is_addr || !is_swift_int_ty(i->results[0]->ty)) {
                    i = i->next;
                    continue;
                }
                int_ty = i->results[0]->ty;
            } else {
                int_ty = idx_val->ty;
            }

            IrValue *root_addr = NULL;
            const Dcl *fld = NULL;
            IrInst *ld = NULL;
            if (!utf8_trace_array_src(i, arr_v, &root_addr, &fld, &ld)) {
                i = i->next;
                continue;
            }
            const Ty *elem_ty = is_get ? out_ad->ty : NULL;
            Utf8ArrChain ch = {0};
            if (!utf8_resolve_arr_chain_ex(m->cx, f->generics, arr_v->ty,
                                           is_get ? idx_val->ty : int_ty,
                                           elem_ty, is_get, &ch)) {
                i = i->next;
                continue;
            }

            /* Require a real instruction after `apply` to split cleanly. */
            if (!i->next) { i = i->next; continue; }

            /* Check if arr_v's ownership can be sunk strictly into slow_bb. */
            IrInst *sole_dest = utf8_find_sole_local_destroy(i, arr_v);
            bool sink_arc = (sole_dest != NULL);

            IrB b = {.m = m, .f = f, .block = bb, .loc = i->loc, .scope = i->scope, .implicit = true};
            IrBlock *cont_bb = utf8_split_block(&b, bb, i->next);
            IrBlock *fast_bb = irb_block(&b);
            IrBlock *slow_bb = irb_block(&b);
            if (slow_bb->id < skip_cap) skip_slow[slow_bb->id] = true;

            utf8_place_after(f, bb, fast_bb);
            utf8_place_after(f, fast_bb, cont_bb);

            IrValue *orig_res = is_count ? i->results[0] : NULL;
            IrValue *cont_param = NULL;
            if (is_count) {
                cont_param = irb_param(&b, cont_bb, int_ty, false, IR_NONE);
                utf8_replace_one(f, arena, orig_res, cont_param);
            }

            IrValue *orig_callee = i->operands[0];
            IrAttrs orig_at = i->at;
            ir_remove(i);

            /* Native check in bb (zero retain/release!). */
            irb_at(&b, bb);
            IrValue *arr_ad = root_addr;
            if (fld) {
                arr_ad = irb_inst(&b, IR_STRUCT_ELEMENT_ADDR_OP, &root_addr, 1,
                                  &(IrAttrs){.decl = fld}, NULL, 0)->results[0];
            }
            IrValue *buf_ad = irb_inst(&b, IR_STRUCT_ELEMENT_ADDR_OP, &arr_ad, 1,
                                       &(IrAttrs){.decl = ch.buffer_field}, NULL, 0)->results[0];
            IrValue *sto_ad = irb_inst(&b, IR_STRUCT_ELEMENT_ADDR_OP, &buf_ad, 1,
                                       &(IrAttrs){.decl = ch.storage_field}, NULL, 0)->results[0];
            IrValue *raw_ad = irb_inst(&b, IR_STRUCT_ELEMENT_ADDR_OP, &sto_ad, 1,
                                       &(IrAttrs){.decl = ch.raw_field}, NULL, 0)->results[0];
            IrValue *raw_rp = irb_inst(&b, IR_ADDRESS_TO_POINTER_OP, &raw_ad, 1, NULL, NULL, 0)->results[0];
            IrValue *bits_ad = irb_inst(&b, IR_POINTER_TO_ADDRESS_OP, &raw_rp, 1,
                                        &(IrAttrs){.ty = i64_ty}, NULL, 0)->results[0];
            IrValue *bits = irb_inst(&b, IR_LOAD_OP, &bits_ad, 1,
                                     &(IrAttrs){.flags = IR_F_TRIVIAL}, NULL, 0)->results[0];
            IrValue *zero = irb_int(&b, i64_ty, 0);
            IrValue *tag_m = irb_int(&b, i64_ty, (int64_t)UINT64_C(0xC000000000000001));
            IrValue *masked = irb_inst(&b, IR_BUILTIN_OP, (IrValue *const[]){bits, tag_m}, 2,
                                       &(IrAttrs){.text = sv_from_cstr("and_Int64")}, &i64_ty, 1)->results[0];
            IrValue *is_tag = irb_inst(&b, IR_BUILTIN_OP, (IrValue *const[]){masked, zero}, 2,
                                       &(IrAttrs){.text = sv_from_cstr("cmp_ne_Int64")}, &i1_ty, 1)->results[0];
            IrValue *is_nil = irb_inst(&b, IR_BUILTIN_OP, (IrValue *const[]){bits, zero}, 2,
                                       &(IrAttrs){.text = sv_from_cstr("cmp_eq_Int64")}, &i1_ty, 1)->results[0];
            IrValue *nonnat = irb_inst(&b, IR_BUILTIN_OP, (IrValue *const[]){is_tag, is_nil}, 2,
                                       &(IrAttrs){.text = sv_from_cstr("or_Int1")}, &i1_ty, 1)->results[0];
            irb_cond_br(&b, nonnat, slow_bb, fast_bb);

            /* Fast path: read count (and element for subscript) straight from native buffer. */
            irb_at(&b, fast_bb);
            IrValue *ptr_m = irb_int(&b, i64_ty, (int64_t)UINT64_C(0x0FFFFFFFFFFFFFF8));
            IrValue *ptr_i = irb_inst(&b, IR_BUILTIN_OP, (IrValue *const[]){bits, ptr_m}, 2,
                                      &(IrAttrs){.text = sv_from_cstr("and_Int64")}, &i64_ty, 1)->results[0];
            IrValue *base_p = irb_inst(&b, IR_BUILTIN_OP, &ptr_i, 1,
                                       &(IrAttrs){.text = sv_from_cstr("inttoptr_RawPointer")},
                                       &rp_ty, 1)->results[0];
            IrValue *off16 = irb_int(&b, i64_ty, 16);
            IrValue *cnt_rp = irb_inst(&b, IR_INDEX_RAW_POINTER_OP, (IrValue *const[]){base_p, off16}, 2,
                                       NULL, NULL, 0)->results[0];
            IrValue *cnt_ad = irb_inst(&b, IR_POINTER_TO_ADDRESS_OP, &cnt_rp, 1,
                                       &(IrAttrs){.ty = i64_ty}, NULL, 0)->results[0];
            IrValue *cnt_v = irb_inst(&b, IR_LOAD_OP, &cnt_ad, 1,
                                      &(IrAttrs){.flags = IR_F_TRIVIAL}, NULL, 0)->results[0];
            if (is_count) {
                IrValue *fast_res = irb_inst(&b, IR_STRUCT_OP, &cnt_v, 1,
                                             &(IrAttrs){.ty = int_ty}, NULL, 0)->results[0];
                irb_br(&b, cont_bb, &fast_res, 1);
            } else {
                IrValue *idx_w = irb_inst(&b, IR_STRUCT_EXTRACT_OP, &idx_val, 1,
                                          &(IrAttrs){.decl = ch.int_value_field}, NULL, 0)->results[0];
                IrValue *oob = irb_inst(&b, IR_BUILTIN_OP, (IrValue *const[]){idx_w, cnt_v}, 2,
                                        &(IrAttrs){.text = sv_from_cstr("cmp_uge_Int64")}, &i1_ty, 1)->results[0];
                (void)irb_inst(&b, IR_COND_FAIL_OP, &oob, 1,
                               &(IrAttrs){.text = sv_from_cstr("Index out of range")}, NULL, 0);
                IrValue *off32 = irb_int(&b, i64_ty, 32);
                IrValue *data_rp = irb_inst(&b, IR_INDEX_RAW_POINTER_OP, (IrValue *const[]){base_p, off32}, 2,
                                            NULL, NULL, 0)->results[0];
                IrValue *data_ad = irb_inst(&b, IR_POINTER_TO_ADDRESS_OP, &data_rp, 1,
                                            &(IrAttrs){.ty = elem_ty}, NULL, 0)->results[0];
                IrValue *elem_ad = irb_inst(&b, IR_INDEX_ADDR_OP, (IrValue *const[]){data_ad, idx_w}, 2,
                                            NULL, NULL, 0)->results[0];
                IrValue *elem_v = irb_inst(&b, IR_LOAD_OP, &elem_ad, 1,
                                           &(IrAttrs){.flags = IR_F_TRIVIAL}, NULL, 0)->results[0];
                irb_store(&b, elem_v, out_ad, IR_F_TRIVIAL);
                irb_br(&b, cont_bb, NULL, 0);
            }

            /* Slow fallback path: reload/copy only on slow path if sink_arc is true. */
            irb_at(&b, slow_bb);
            IrValue *slow_arr = arr_v;
            if (sink_arc) {
                IrValue *s_ad = root_addr;
                if (fld) {
                    s_ad = irb_inst(&b, IR_STRUCT_ELEMENT_ADDR_OP, &root_addr, 1,
                                    &(IrAttrs){.decl = fld}, NULL, 0)->results[0];
                }
                slow_arr = irb_load(&b, s_ad, IR_F_COPY);
            }
            if (is_count) {
                IrValue *sops[2] = {orig_callee, slow_arr};
                IrInst *sa = irb_inst(&b, IR_APPLY_OP, sops, 2, &orig_at, NULL, 0);
                sa->at.flags |= IR_F_IMPLICIT;
                IrValue *sres = sa->results[0];
                if (sink_arc) irb_destroy(&b, slow_arr);
                irb_br(&b, cont_bb, &sres, 1);
            } else {
                IrValue *sops[4] = {orig_callee, out_ad, idx_val, slow_arr};
                IrInst *sa = irb_inst(&b, IR_APPLY_OP, sops, 4, &orig_at, NULL, 0);
                sa->at.flags |= IR_F_IMPLICIT;
                if (sink_arc) irb_destroy(&b, slow_arr);
                irb_br(&b, cont_bb, NULL, 0);
            }

            if (sink_arc) {
                if (sole_dest->block) ir_remove(sole_dest);
                utf8_cleanup_dead_arr_chain(arr_v, NULL);
            }

            changed = true;
            rewrites++;
            break; /* cont_bb is placed right after fast_bb and will be visited next */
        }
    }
    if (changed) ir_preds(f);
    return changed;
}

/* ---- Hoist loop-invariant native-buffer checks for read-only struct Array fields ---- */

typedef struct Utf8HoistSite {
    IrBlock *bb;
    IrBlock *fast_bb;
    IrValue *root;
    const Dcl *fld;
    const Dcl *buf_fld;
    const Dcl *sto_fld;
    const Dcl *raw_fld;
    IrValue *bits_v;
    IrValue *nonnat_v;
} Utf8HoistSite;

static bool utf8_is_i64_lit_eq(const IrValue *v, uint64_t want) {
    if (!v || !v->def || v->def->op != IR_INTEGER_LITERAL_OP) return false;
    StrView s = v->def->at.text;
    if (!s.ptr || !s.len) return false;
    bool neg = false;
    if (s.ptr[0] == '-') {
        neg = true;
        s.ptr++;
        s.len--;
    }
    uint64_t mag = 0;
    if (!parse_u64_decimal(s, &mag)) return false;
    uint64_t got = neg ? (UINT64_C(0) - mag) : mag;
    return got == want;
}

static bool utf8_is_nonnat_builtin_or(const IrValue *v, IrValue **bits_out) {
    if (!v || !v->def || v->def->op != IR_BUILTIN_OP || v->def->operand_count != 2 ||
        !sv_same_cstr(v->def->at.text, "or_Int1"))
        return false;
    IrValue *a = v->def->operands[0], *b = v->def->operands[1];
    if (!a || !b || !a->def || !b->def) return false;
    if (a->def->op != IR_BUILTIN_OP || b->def->op != IR_BUILTIN_OP) return false;
    if (sv_same_cstr(b->def->at.text, "cmp_ne_Int64") &&
        sv_same_cstr(a->def->at.text, "cmp_eq_Int64")) {
        IrValue *tmp = a; a = b; b = tmp;
    }
    if (!sv_same_cstr(a->def->at.text, "cmp_ne_Int64") ||
        !sv_same_cstr(b->def->at.text, "cmp_eq_Int64"))
        return false;
    if (a->def->operand_count != 2 || b->def->operand_count != 2) return false;
    if (!utf8_is_i64_lit_eq(a->def->operands[1], 0) ||
        !utf8_is_i64_lit_eq(b->def->operands[1], 0))
        return false;
    IrValue *bits = b->def->operands[0];
    IrValue *masked = a->def->operands[0];
    if (!bits || !masked || !masked->def || masked->def->op != IR_BUILTIN_OP ||
        masked->def->operand_count != 2 || !sv_same_cstr(masked->def->at.text, "and_Int64"))
        return false;
    if (masked->def->operands[0] != bits) return false;
    if (!utf8_is_i64_lit_eq(masked->def->operands[1], UINT64_C(0xC000000000000001)))
        return false;
    *bits_out = bits;
    return true;
}

static bool utf8_match_raw_bits_load(IrValue *bits, IrValue **root_out, const Dcl **fld_out,
                                     const Dcl **buf_out, const Dcl **sto_out, const Dcl **raw_out) {
    if (!bits || !bits->def || bits->def->op != IR_LOAD_OP ||
        !(bits->def->at.flags & IR_F_TRIVIAL) || bits->def->operand_count != 1)
        return false;
    IrValue *p2a = bits->def->operands[0];
    if (!p2a || !p2a->def || p2a->def->op != IR_POINTER_TO_ADDRESS_OP ||
        p2a->def->operand_count != 1)
        return false;
    IrValue *a2p = p2a->def->operands[0];
    if (!a2p || !a2p->def || a2p->def->op != IR_ADDRESS_TO_POINTER_OP ||
        a2p->def->operand_count != 1)
        return false;
    IrValue *raw_ad = a2p->def->operands[0];
    if (!raw_ad || !raw_ad->def || raw_ad->def->op != IR_STRUCT_ELEMENT_ADDR_OP ||
        raw_ad->def->operand_count != 1 || !raw_ad->def->at.decl)
        return false;
    IrValue *sto_ad = raw_ad->def->operands[0];
    if (!sto_ad || !sto_ad->def || sto_ad->def->op != IR_STRUCT_ELEMENT_ADDR_OP ||
        sto_ad->def->operand_count != 1 || !sto_ad->def->at.decl)
        return false;
    IrValue *buf_ad = sto_ad->def->operands[0];
    if (!buf_ad || !buf_ad->def || buf_ad->def->op != IR_STRUCT_ELEMENT_ADDR_OP ||
        buf_ad->def->operand_count != 1 || !buf_ad->def->at.decl)
        return false;
    IrValue *arr_ad = buf_ad->def->operands[0];
    if (!arr_ad || !arr_ad->def || arr_ad->def->op != IR_STRUCT_ELEMENT_ADDR_OP ||
        arr_ad->def->operand_count != 1 || !arr_ad->def->at.decl)
        return false;
    IrValue *root = utf8_unwrap_any_access(arr_ad->def->operands[0]);
    if (!root || !root->is_addr) return false;
    *root_out = root;
    *fld_out = arr_ad->def->at.decl;
    *buf_out = buf_ad->def->at.decl;
    *sto_out = sto_ad->def->at.decl;
    *raw_out = raw_ad->def->at.decl;
    return true;
}

static bool utf8_addr_only_read_rec(const IrFunc *f, const IrValue *v, int depth) {
    if (depth > 8) return false;
    for (uint32_t bi = 0; bi < f->blocks.count; bi++) {
        for (const IrInst *u = f->blocks.items[bi]->first; u; u = u->next) {
            for (uint32_t k = 0; k < u->operand_count; k++) {
                if (u->operands[k] != v) continue;
                if (u->op == IR_END_ACCESS_OP || u->op == IR_END_BORROW_OP) continue;
                if (u->op == IR_LOAD_OP) continue;
                if (u->op == IR_STRUCT_ELEMENT_ADDR_OP ||
                    u->op == IR_ADDRESS_TO_POINTER_OP ||
                    u->op == IR_POINTER_TO_ADDRESS_OP) {
                    if (u->result_count != 1 || !utf8_addr_only_read_rec(f, u->results[0], depth + 1))
                        return false;
                    continue;
                }
                if (u->op == IR_BEGIN_ACCESS_OP && u->at.number == IR_ACCESS_READ &&
                    u->result_count == 1) {
                    if (!utf8_addr_only_read_rec(f, u->results[0], depth + 1)) return false;
                    continue;
                }
                return false;
            }
        }
    }
    return true;
}

typedef struct Utf8FieldInvEntry {
    const IrFunc *f;
    const IrValue *root;
    const Dcl *fld;
} Utf8FieldInvEntry;

static bool utf8_field_is_invariant_param_rec(const IrFunc *f, const IrValue *root,
                                              const Dcl *fld,
                                              Utf8FieldInvEntry *seen, uint32_t *nseen,
                                              uint32_t depth);

static bool utf8_operand_aliases_addr(const IrValue *cand, const IrValue *root,
                                      const IrValue *tok) {
    const IrValue *aj = cand;
    for (int h = 0; h < 8 && aj; h++) {
        if (aj == root || aj == tok) return true;
        if (!aj->def || aj->def->operand_count < 1) break;
        IrOp op = aj->def->op;
        if (op == IR_STRUCT_ELEMENT_ADDR_OP || op == IR_TUPLE_ELEMENT_ADDR_OP ||
            op == IR_BEGIN_ACCESS_OP || op == IR_ADDRESS_TO_POINTER_OP ||
            op == IR_POINTER_TO_ADDRESS_OP) {
            aj = aj->def->operands[0];
            continue;
        }
        break;
    }
    return false;
}

static bool utf8_tok_preserves_field(const IrFunc *f, const IrValue *root,
                                     const IrValue *tok, const Dcl *fld,
                                     bool is_read,
                                     Utf8FieldInvEntry *seen, uint32_t *nseen,
                                     uint32_t depth) {
    if (depth > 12u || !tok) return false;
    for (uint32_t bi = 0; bi < f->blocks.count; bi++) {
        for (const IrInst *u = f->blocks.items[bi]->first; u; u = u->next) {
            for (uint32_t k = 0; k < u->operand_count; k++) {
                if (u->operands[k] != tok) continue;
                if (u->op == IR_END_ACCESS_OP) continue;
                if ((is_read || tok == root) && u->op == IR_LOAD_OP &&
                    (u->at.flags & (IR_F_COPY | IR_F_TRIVIAL)))
                    continue;
                if (u->op == IR_STRUCT_ELEMENT_ADDR_OP && u->result_count == 1) {
                    if (u->at.decl == fld && !utf8_addr_only_read_rec(f, u->results[0], 0))
                        return false;
                    continue;
                }
                if (u->op == IR_BEGIN_ACCESS_OP && u->result_count == 1) {
                    bool child_read = is_read || (u->at.number == IR_ACCESS_READ);
                    if (!utf8_tok_preserves_field(f, root, u->results[0], fld, child_read,
                                                  seen, nseen, depth + 1u))
                        return false;
                    continue;
                }
                if (u->op == IR_APPLY_OP && !is_read && k >= 1 && u->operands[0] &&
                    u->operands[0]->def && u->operands[0]->def->op == IR_FUNCTION_REF_OP) {
                    const IrFunc *cf = u->operands[0]->def->at.func;
                    if (!cf || cf->is_declaration || cf->refused ||
                        cf->stage != IR_CANONICAL || !cf->blocks.count)
                        return false;
                    for (uint32_t j = 1; j < u->operand_count; j++) {
                        if (j == k) continue;
                        if (utf8_operand_aliases_addr(u->operands[j], root, tok))
                            return false;
                    }
                    const IrBlock *ce = cf->blocks.items[0];
                    uint32_t pidx = k - 1u;
                    if (!ce || pidx >= ce->params.count ||
                        u->operand_count - 1u != ce->params.count)
                        return false;
                    const IrValue *cp = ce->params.items[pidx];
                    if (!cp || !cp->is_addr || cp->ty != root->ty) return false;
                    if (!utf8_field_is_invariant_param_rec(cf, cp, fld, seen, nseen, depth + 1u))
                        return false;
                    continue;
                }
                return false;
            }
        }
    }
    return true;
}

static bool utf8_field_is_invariant_param_rec(const IrFunc *f, const IrValue *root,
                                              const Dcl *fld,
                                              Utf8FieldInvEntry *seen, uint32_t *nseen,
                                              uint32_t depth) {
    if (depth > 12u || !f || !f->blocks.count || !root || !root->is_addr || !fld) return false;
    const IrBlock *entry = f->blocks.items[0];
    bool is_param = false;
    for (uint32_t p = 0; p < entry->params.count; p++) {
        if (entry->params.items[p] == root) { is_param = true; break; }
    }
    if (!is_param) return false;
    for (uint32_t i = 0; i < *nseen; i++) {
        if (seen[i].f == f && seen[i].root == root && seen[i].fld == fld) return true;
    }
    if (*nseen >= 32u) return false;
    seen[(*nseen)++] = (Utf8FieldInvEntry){.f = f, .root = root, .fld = fld};
    return utf8_tok_preserves_field(f, root, root, fld, false, seen, nseen, depth);
}

static bool utf8_field_is_invariant_param(const IrFunc *f, const IrValue *root, const Dcl *fld) {
    Utf8FieldInvEntry seen[32];
    uint32_t nseen = 0;
    return utf8_field_is_invariant_param_rec(f, root, fld, seen, &nseen, 0);
}

static bool hoist_invariant_struct_array_checks(IrModule *m, IrFunc *f, Arena *arena) {
    if (!m->cx || !m->cx->options || m->cx->options->optimize != ONE_LEVEL_SPEED) return false;
    if (f->blocks.count < 2 || f->blocks.count + 4u > 512u) return false;
    const Ty *i64_ty = ty_builtin(m->cx, "Int64");
    const Ty *i1_ty = ty_builtin(m->cx, "Int1");
    const Ty *rp_ty = ty_builtin(m->cx, "RawPointer");
    if (!i64_ty || !i1_ty || !rp_ty) return false;

    IrBlock *entry = f->blocks.items[0];
    if (!entry || !entry->last ||
        (entry->last->op != IR_BR_OP && entry->last->op != IR_COND_BR_OP))
        return false;

    Utf8HoistSite *sites = NULL;
    uint32_t n_sites = 0, cap_sites = 0;
    for (uint32_t bi = 0; bi < f->blocks.count; bi++) {
        IrBlock *bb = f->blocks.items[bi];
        if (!bb || !bb->last || bb->last->op != IR_COND_BR_OP || bb->last->at.succ_count != 2)
            continue;
        IrValue *nonnat = bb->last->operands[0];
        IrValue *bits = NULL;
        if (!utf8_is_nonnat_builtin_or(nonnat, &bits)) continue;
        IrValue *root = NULL;
        const Dcl *fld = NULL, *bf = NULL, *sf = NULL, *rf = NULL;
        if (!utf8_match_raw_bits_load(bits, &root, &fld, &bf, &sf, &rf)) continue;
        if (n_sites == cap_sites) {
            uint32_t nc = cap_sites ? cap_sites * 2u : 16u;
            Utf8HoistSite *ns = ONE_NEW_N(arena, Utf8HoistSite, nc);
            if (n_sites) memcpy(ns, sites, sizeof(Utf8HoistSite) * n_sites);
            sites = ns;
            cap_sites = nc;
        }
        sites[n_sites++] = (Utf8HoistSite){
            .bb = bb,
            .fast_bb = bb->last->at.succs[1].block,
            .root = root,
            .fld = fld,
            .buf_fld = bf,
            .sto_fld = sf,
            .raw_fld = rf,
            .bits_v = bits,
            .nonnat_v = nonnat,
        };
    }
    if (n_sites < 2u) return false;

    bool changed = false;
    bool *done = ONE_NEW_N(arena, bool, n_sites);
    for (uint32_t si = 0; si < n_sites; si++) {
        if (done[si]) continue;
        if (f->blocks.count + 4u > 512u) break;
        IrValue *root = sites[si].root;
        const Dcl *fld = sites[si].fld;
        uint32_t group_cnt = 0;
        for (uint32_t j = si; j < n_sites; j++) {
            if (!done[j] && sites[j].root == root && sites[j].fld == fld) group_cnt++;
        }
        if (group_cnt < 2u) continue;
        if (!utf8_field_is_invariant_param(f, root, fld)) continue;

        /* Split entry right before entry->last so the hoisted check dominates all sites. */
        entry = f->blocks.items[0];
        if (!entry || !entry->last ||
            (entry->last->op != IR_BR_OP && entry->last->op != IR_COND_BR_OP))
            break;

        IrB b = {.m = m, .f = f, .block = entry, .loc = entry->last->loc,
                 .scope = entry->last->scope, .implicit = true};
        IrBlock *entry_tail = utf8_split_block(&b, entry, entry->last);
        IrBlock *h_fast = irb_block(&b);
        IrBlock *h_slow = irb_block(&b);
        IrBlock *h_join = irb_block(&b);

        utf8_place_after(f, entry, h_fast);
        utf8_place_after(f, h_fast, h_slow);
        utf8_place_after(f, h_slow, h_join);
        utf8_place_after(f, h_join, entry_tail);

        IrValue *h_nonnat_p = irb_param(&b, h_join, i1_ty, false, IR_NONE);
        IrValue *h_base_p = irb_param(&b, h_join, rp_ty, false, IR_NONE);
        IrValue *h_cnt_p = irb_param(&b, h_join, i64_ty, false, IR_NONE);

        irb_at(&b, entry);
        IrValue *arr_ad = irb_inst(&b, IR_STRUCT_ELEMENT_ADDR_OP, &root, 1,
                                   &(IrAttrs){.decl = fld}, NULL, 0)->results[0];
        IrValue *buf_ad = irb_inst(&b, IR_STRUCT_ELEMENT_ADDR_OP, &arr_ad, 1,
                                   &(IrAttrs){.decl = sites[si].buf_fld}, NULL, 0)->results[0];
        IrValue *sto_ad = irb_inst(&b, IR_STRUCT_ELEMENT_ADDR_OP, &buf_ad, 1,
                                   &(IrAttrs){.decl = sites[si].sto_fld}, NULL, 0)->results[0];
        IrValue *raw_ad = irb_inst(&b, IR_STRUCT_ELEMENT_ADDR_OP, &sto_ad, 1,
                                   &(IrAttrs){.decl = sites[si].raw_fld}, NULL, 0)->results[0];
        IrValue *raw_rp = irb_inst(&b, IR_ADDRESS_TO_POINTER_OP, &raw_ad, 1, NULL, NULL, 0)->results[0];
        IrValue *bits_ad = irb_inst(&b, IR_POINTER_TO_ADDRESS_OP, &raw_rp, 1,
                                    &(IrAttrs){.ty = i64_ty}, NULL, 0)->results[0];
        IrValue *h_bits = irb_inst(&b, IR_LOAD_OP, &bits_ad, 1,
                                   &(IrAttrs){.flags = IR_F_TRIVIAL}, NULL, 0)->results[0];
        IrValue *zero = irb_int(&b, i64_ty, 0);
        IrValue *tag_m = irb_int(&b, i64_ty, (int64_t)UINT64_C(0xC000000000000001));
        IrValue *masked = irb_inst(&b, IR_BUILTIN_OP, (IrValue *const[]){h_bits, tag_m}, 2,
                                   &(IrAttrs){.text = sv_from_cstr("and_Int64")}, &i64_ty, 1)->results[0];
        IrValue *is_tag = irb_inst(&b, IR_BUILTIN_OP, (IrValue *const[]){masked, zero}, 2,
                                   &(IrAttrs){.text = sv_from_cstr("cmp_ne_Int64")}, &i1_ty, 1)->results[0];
        IrValue *is_nil = irb_inst(&b, IR_BUILTIN_OP, (IrValue *const[]){h_bits, zero}, 2,
                                   &(IrAttrs){.text = sv_from_cstr("cmp_eq_Int64")}, &i1_ty, 1)->results[0];
        IrValue *h_nonnat = irb_inst(&b, IR_BUILTIN_OP, (IrValue *const[]){is_tag, is_nil}, 2,
                                     &(IrAttrs){.text = sv_from_cstr("or_Int1")}, &i1_ty, 1)->results[0];
        irb_cond_br(&b, h_nonnat, h_slow, h_fast);

        irb_at(&b, h_fast);
        IrValue *ptr_m = irb_int(&b, i64_ty, (int64_t)UINT64_C(0x0FFFFFFFFFFFFFF8));
        IrValue *ptr_i = irb_inst(&b, IR_BUILTIN_OP, (IrValue *const[]){h_bits, ptr_m}, 2,
                                  &(IrAttrs){.text = sv_from_cstr("and_Int64")}, &i64_ty, 1)->results[0];
        IrValue *base_f = irb_inst(&b, IR_BUILTIN_OP, &ptr_i, 1,
                                   &(IrAttrs){.text = sv_from_cstr("inttoptr_RawPointer")},
                                   &rp_ty, 1)->results[0];
        IrValue *off16 = irb_int(&b, i64_ty, 16);
        IrValue *cnt_rp = irb_inst(&b, IR_INDEX_RAW_POINTER_OP, (IrValue *const[]){base_f, off16}, 2,
                                   NULL, NULL, 0)->results[0];
        IrValue *cnt_ad = irb_inst(&b, IR_POINTER_TO_ADDRESS_OP, &cnt_rp, 1,
                                   &(IrAttrs){.ty = i64_ty}, NULL, 0)->results[0];
        IrValue *cnt_f = irb_inst(&b, IR_LOAD_OP, &cnt_ad, 1,
                                  &(IrAttrs){.flags = IR_F_TRIVIAL}, NULL, 0)->results[0];
        irb_br(&b, h_join, (IrValue *const[]){h_nonnat, base_f, cnt_f}, 3);

        irb_at(&b, h_slow);
        IrValue *null_p = irb_inst(&b, IR_BUILTIN_OP, &zero, 1,
                                   &(IrAttrs){.text = sv_from_cstr("inttoptr_RawPointer")},
                                   &rp_ty, 1)->results[0];
        irb_br(&b, h_join, (IrValue *const[]){h_nonnat, null_p, zero}, 3);

        irb_at(&b, h_join);
        irb_br(&b, entry_tail, NULL, 0);

        /* Rewrite every site using (root, fld) to reuse (h_nonnat_p, h_base_p, h_cnt_p). */
        for (uint32_t j = si; j < n_sites; j++) {
            if (done[j] || sites[j].root != root || sites[j].fld != fld) continue;
            done[j] = true;
            utf8_replace_one(f, arena, sites[j].nonnat_v, h_nonnat_p);
            IrBlock *fb = sites[j].fast_bb;
            if (!fb) continue;
            for (IrInst *it = fb->first; it; it = it->next) {
                if (it->op == IR_BUILTIN_OP && it->operand_count == 1 && it->result_count == 1 &&
                    sv_same_cstr(it->at.text, "inttoptr_RawPointer")) {
                    IrValue *pi = it->operands[0];
                    if (pi && pi->def && pi->def->op == IR_BUILTIN_OP &&
                        pi->def->operand_count == 2 &&
                        sv_same_cstr(pi->def->at.text, "and_Int64") &&
                        pi->def->operands[0] == sites[j].bits_v &&
                        utf8_is_i64_lit_eq(pi->def->operands[1], UINT64_C(0x0FFFFFFFFFFFFFF8))) {
                        utf8_replace_one(f, arena, it->results[0], h_base_p);
                    }
                }
            }
            for (IrInst *it = fb->first; it; ) {
                IrInst *next = it->next;
                if (it->op == IR_LOAD_OP && it->operand_count == 1 && it->result_count == 1 &&
                    (it->at.flags & IR_F_TRIVIAL)) {
                    IrValue *p2a = it->operands[0];
                    if (p2a && p2a->def && p2a->def->op == IR_POINTER_TO_ADDRESS_OP &&
                        p2a->def->operand_count == 1 && p2a->ty == i64_ty) {
                        IrValue *idxp = p2a->def->operands[0];
                        if (idxp && idxp->def && idxp->def->op == IR_INDEX_RAW_POINTER_OP &&
                            idxp->def->operand_count == 2 &&
                            idxp->def->operands[0] == h_base_p &&
                            utf8_is_i64_lit_eq(idxp->def->operands[1], 16)) {
                            utf8_replace_one(f, arena, it->results[0], h_cnt_p);
                            ir_remove(it);
                        }
                    }
                }
                it = next;
            }
            /* Remove dead nonnat check expression tree before trying to remove bv's load. */
            IrValue *nv = sites[j].nonnat_v;
            if (nv && nv->uses == 0 && nv->def && nv->def->op == IR_BUILTIN_OP &&
                nv->def->operand_count == 2 && nv->def->block) {
                IrInst *ni = nv->def;
                IrInst *na = ni->operands[0] ? ni->operands[0]->def : NULL;
                IrInst *nb = ni->operands[1] ? ni->operands[1]->def : NULL;
                ir_remove(ni);
                if (na && na->result_count == 1 && na->results[0]->uses == 0 &&
                    na->op == IR_BUILTIN_OP && na->block) {
                    IrInst *nm = (na->operand_count >= 1 && na->operands[0]) ? na->operands[0]->def : NULL;
                    ir_remove(na);
                    if (nm && nm->result_count == 1 && nm->results[0]->uses == 0 &&
                        nm->op == IR_BUILTIN_OP && nm->block &&
                        sv_same_cstr(nm->at.text, "and_Int64")) {
                        ir_remove(nm);
                    }
                }
                if (nb && nb->result_count == 1 && nb->results[0]->uses == 0 &&
                    nb->op == IR_BUILTIN_OP && nb->block) {
                    IrInst *nm = (nb->operand_count >= 1 && nb->operands[0]) ? nb->operands[0]->def : NULL;
                    ir_remove(nb);
                    if (nm && nm->result_count == 1 && nm->results[0]->uses == 0 &&
                        nm->op == IR_BUILTIN_OP && nm->block &&
                        sv_same_cstr(nm->at.text, "and_Int64")) {
                        ir_remove(nm);
                    }
                }
            }
            /* Clean up dead raw-bits load + temporary store_borrow if unused. */
            IrValue *bv = sites[j].bits_v;
            if (bv && bv->def && bv->def->op == IR_LOAD_OP && (bv->def->at.flags & IR_F_TRIVIAL)) {
                IrInst *ld_i = bv->def;
                IrInst *p2a = ld_i->operand_count == 1 ? ld_i->operands[0]->def : NULL;
                IrInst *a2p = (p2a && p2a->op == IR_POINTER_TO_ADDRESS_OP && p2a->operand_count == 1)
                    ? p2a->operands[0]->def : NULL;
                IrInst *raw = (a2p && a2p->op == IR_ADDRESS_TO_POINTER_OP && a2p->operand_count == 1)
                    ? a2p->operands[0]->def : NULL;
                IrInst *sto = (raw && raw->op == IR_STRUCT_ELEMENT_ADDR_OP && raw->operand_count == 1)
                    ? raw->operands[0]->def : NULL;
                IrInst *buf = (sto && sto->op == IR_STRUCT_ELEMENT_ADDR_OP && sto->operand_count == 1)
                    ? sto->operands[0]->def : NULL;
                IrInst *sb = (buf && buf->op == IR_STRUCT_ELEMENT_ADDR_OP && buf->operand_count == 1)
                    ? buf->operands[0]->def : NULL;
                if (bv->uses == 0 && sb && sb->op == IR_STRUCT_ELEMENT_ADDR_OP &&
                    buf->results[0]->uses == 1u && sto->results[0]->uses == 1u &&
                    raw->results[0]->uses == 1u && a2p->results[0]->uses == 1u &&
                    p2a->results[0]->uses == 1u) {
                    ir_remove(ld_i);
                    ir_remove(p2a);
                    ir_remove(a2p);
                    ir_remove(raw);
                    ir_remove(sto);
                    ir_remove(buf);
                    if (sb->results[0]->uses == 0) ir_remove(sb);
                    continue;
                }
                bool only_nonnat_use = (bv->uses == 0);
                if (!only_nonnat_use && ld_i->block) {
                    /* All remaining uses must be pure dead ops we already replaced. */
                    only_nonnat_use = true;
                    for (const IrInst *u = ld_i->next; u; u = u->next) {
                        for (uint32_t k = 0; k < u->operand_count; k++) {
                            if (u->operands[k] == bv) {
                                if (u->op != IR_BUILTIN_OP || u->results[0]->uses != 0)
                                    only_nonnat_use = false;
                            }
                        }
                    }
                }
                if (only_nonnat_use && sb && sb->op == IR_STORE_BORROW_OP &&
                    sb->operand_count == 2 && sb->result_count == 1) {
                    IrValue *sbv = sb->results[0];
                    IrValue *tmp = sb->operands[1];
                    /* Only remove if sbv's sole uses are buf and one end_borrow,
                     * and tmp's sole uses are sb and one dealloc_stack. */
                    IrInst *eb = NULL, *da = NULL;
                    uint32_t sb_uses = 0, tmp_uses = 0;
                    for (IrInst *it = ld_i->next; it; it = it->next) {
                        if (it->op == IR_END_BORROW_OP && it->operand_count == 1 &&
                            it->operands[0] == sbv) { eb = it; sb_uses++; }
                        if (it->op == IR_DEALLOC_STACK_OP && it->operand_count == 1 &&
                            it->operands[0] == tmp) { da = it; tmp_uses++; }
                    }
                    if (eb && da && sb_uses == 1u && tmp_uses == 1u &&
                        sbv->uses == 2u && tmp->uses == 2u &&
                        tmp->def && tmp->def->op == IR_ALLOC_STACK_OP &&
                        buf->results[0]->uses == 1u && sto->results[0]->uses == 1u &&
                        raw->results[0]->uses == 1u && a2p->results[0]->uses == 1u &&
                        p2a->results[0]->uses == 1u) {
                        /* Remove dead consumers of bv first so bv->uses == 0. */
                        for (IrInst *it = ld_i->next; it; ) {
                            IrInst *nx = it->next;
                            if (it->op == IR_BUILTIN_OP && it->result_count == 1 &&
                                it->results[0]->uses == 0) {
                                bool uses_bv = false;
                                for (uint32_t k = 0; k < it->operand_count; k++)
                                    if (it->operands[k] == bv) uses_bv = true;
                                if (uses_bv) ir_remove(it);
                            }
                            it = nx;
                        }
                        if (bv->uses == 0) {
                            ir_remove(ld_i);
                            ir_remove(p2a);
                            ir_remove(a2p);
                            ir_remove(raw);
                            ir_remove(sto);
                            ir_remove(buf);
                            ir_remove(eb);
                            ir_remove(sb);
                            ir_remove(da);
                            ir_remove(tmp->def);
                        }
                    }
                }
            }
        }
        changed = true;
    }
    if (changed) ir_preds(f);
    return changed;
}

/* ---- Hoist loop-invariant native-buffer checks for read-only Array value parameters ---- */

static IrValue *utf8_unwrap_val_copies(IrValue *v) {
    for (int depth = 0; depth < 8 && v && v->def; depth++) {
        IrOp op = v->def->op;
        if ((op == IR_COPY_VALUE_OP || op == IR_BEGIN_BORROW_OP ||
             op == IR_MOVE_VALUE_OP || op == IR_UNCHECKED_OWNERSHIP_OP) &&
            v->def->operand_count == 1) {
            v = v->def->operands[0];
            continue;
        }
        break;
    }
    return v;
}

static bool utf8_match_param_raw_bits_load(const IrFunc *f, IrValue *bits, IrValue **param_out,
                                           const Dcl **buf_out, const Dcl **sto_out,
                                           const Dcl **raw_out) {
    if (!f->blocks.count || !bits || !bits->def) return false;

    IrValue *src = NULL;
    const Dcl *buf_fld = NULL, *sto_fld = NULL, *raw_fld = NULL;

    if (bits->def->op == IR_BUILTIN_OP && bits->def->operand_count == 1 &&
        sv_same_cstr(bits->def->at.text, "castBitPatternFromBridgeObject")) {
        IrValue *raw_v = bits->def->operands[0];
        if (!raw_v || !raw_v->def || raw_v->def->op != IR_STRUCT_EXTRACT_OP ||
            raw_v->def->operand_count != 1 || !raw_v->def->at.decl)
            return false;
        IrValue *sto_v = raw_v->def->operands[0];
        if (!sto_v || !sto_v->def || sto_v->def->op != IR_STRUCT_EXTRACT_OP ||
            sto_v->def->operand_count != 1 || !sto_v->def->at.decl)
            return false;
        IrValue *buf_v = sto_v->def->operands[0];
        if (!buf_v || !buf_v->def || buf_v->def->op != IR_STRUCT_EXTRACT_OP ||
            buf_v->def->operand_count != 1 || !buf_v->def->at.decl)
            return false;
        src = buf_v->def->operands[0];
        buf_fld = buf_v->def->at.decl;
        sto_fld = sto_v->def->at.decl;
        raw_fld = raw_v->def->at.decl;
    } else if (bits->def->op == IR_LOAD_OP && (bits->def->at.flags & IR_F_TRIVIAL) &&
               bits->def->operand_count == 1) {
        IrValue *p2a = bits->def->operands[0];
        if (!p2a || !p2a->def || p2a->def->op != IR_POINTER_TO_ADDRESS_OP ||
            p2a->def->operand_count != 1)
            return false;
        IrValue *a2p = p2a->def->operands[0];
        if (!a2p || !a2p->def || a2p->def->op != IR_ADDRESS_TO_POINTER_OP ||
            a2p->def->operand_count != 1)
            return false;
        IrValue *raw_ad = a2p->def->operands[0];
        if (!raw_ad || !raw_ad->def || raw_ad->def->op != IR_STRUCT_ELEMENT_ADDR_OP ||
            raw_ad->def->operand_count != 1 || !raw_ad->def->at.decl)
            return false;
        IrValue *sto_ad = raw_ad->def->operands[0];
        if (!sto_ad || !sto_ad->def || sto_ad->def->op != IR_STRUCT_ELEMENT_ADDR_OP ||
            sto_ad->def->operand_count != 1 || !sto_ad->def->at.decl)
            return false;
        IrValue *buf_ad = sto_ad->def->operands[0];
        if (!buf_ad || !buf_ad->def || buf_ad->def->op != IR_STRUCT_ELEMENT_ADDR_OP ||
            buf_ad->def->operand_count != 1 || !buf_ad->def->at.decl)
            return false;
        IrValue *arr_ad = utf8_unwrap_read_access(buf_ad->def->operands[0]);
        if (!arr_ad || !arr_ad->def) return false;
        if (arr_ad->def->op == IR_STORE_BORROW_OP && arr_ad->def->operand_count == 2) {
            src = arr_ad->def->operands[0];
        } else if (arr_ad->def->op == IR_ALLOC_STACK_OP) {
            uint32_t stores = 0;
            for (uint32_t bi = 0; bi < f->blocks.count; bi++) {
                for (const IrInst *it = f->blocks.items[bi]->first; it; it = it->next) {
                    if (it->op == IR_STORE_OP && it->operand_count == 2 && it->operands[1] == arr_ad) {
                        stores++;
                        src = it->operands[0];
                    }
                }
            }
            if (stores != 1u || !src) return false;
        } else {
            return false;
        }
        buf_fld = buf_ad->def->at.decl;
        sto_fld = sto_ad->def->at.decl;
        raw_fld = raw_ad->def->at.decl;
    } else {
        return false;
    }

    IrValue *p = utf8_unwrap_val_copies(src);
    if (!p || p->def || p->is_addr || p->own == IR_UNOWNED) return false;
    const IrBlock *entry = f->blocks.items[0];
    bool is_param = false;
    for (uint32_t k = 0; k < entry->params.count; k++) {
        if (entry->params.items[k] == p) { is_param = true; break; }
    }
    if (!is_param) return false;

    *param_out = p;
    *buf_out = buf_fld;
    *sto_out = sto_fld;
    *raw_out = raw_fld;
    return true;
}

static bool utf8_val_only_bitcast_read_rec(const IrFunc *f, const IrValue *v, int depth) {
    if (depth > 6 || !v) return false;
    for (uint32_t bi = 0; bi < f->blocks.count; bi++) {
        for (const IrInst *u = f->blocks.items[bi]->first; u; u = u->next) {
            for (uint32_t k = 0; k < u->operand_count; k++) {
                if (u->operands[k] != v) continue;
                if (u->op == IR_END_BORROW_OP || u->op == IR_DESTROY_VALUE_OP ||
                    u->op == IR_DEBUG_VALUE_OP || u->op == IR_FIX_LIFETIME_OP)
                    continue;
                if (u->op == IR_STRUCT_EXTRACT_OP && u->result_count == 1) {
                    if (!utf8_val_only_bitcast_read_rec(f, u->results[0], depth + 1))
                        return false;
                    continue;
                }
                if (u->op == IR_BUILTIN_OP && u->operand_count == 1 &&
                    sv_same_cstr(u->at.text, "castBitPatternFromBridgeObject"))
                    continue;
                return false;
            }
        }
    }
    return true;
}

static bool utf8_param_array_is_invariant_rec(const IrFunc *f, const IrValue *v,
                                              const IrValue **seen, uint32_t *nseen,
                                              int depth) {
    if (depth > 10 || !v) return false;
    for (uint32_t k = 0; k < *nseen; k++) {
        if (seen[k] == v) return true;
    }
    if (*nseen >= 64u) return false;
    seen[(*nseen)++] = v;

    for (uint32_t bi = 0; bi < f->blocks.count; bi++) {
        for (const IrInst *u = f->blocks.items[bi]->first; u; u = u->next) {
            for (uint32_t k = 0; k < u->operand_count; k++) {
                if (u->operands[k] != v) continue;
                switch (u->op) {
                case IR_END_BORROW_OP:
                case IR_DESTROY_VALUE_OP:
                case IR_END_LIFETIME_OP:
                case IR_DEBUG_VALUE_OP:
                case IR_FIX_LIFETIME_OP:
                case IR_END_ACCESS_OP:
                case IR_DESTROY_ADDR_OP:
                case IR_DEALLOC_STACK_OP:
                case IR_LOAD_OP:
                    break;
                case IR_COPY_VALUE_OP:
                case IR_BEGIN_BORROW_OP:
                case IR_MOVE_VALUE_OP:
                case IR_UNCHECKED_OWNERSHIP_OP:
                    if (u->result_count != 1 ||
                        !utf8_param_array_is_invariant_rec(f, u->results[0], seen, nseen, depth + 1))
                        return false;
                    break;
                case IR_STORE_BORROW_OP:
                    if (k != 0 || u->result_count != 1 ||
                        !utf8_addr_only_read_rec(f, u->results[0], 0))
                        return false;
                    break;
                case IR_STORE_OP:
                    if (k != 0 || u->operand_count != 2 || !u->operands[1]->def ||
                        u->operands[1]->def->op != IR_ALLOC_STACK_OP)
                        return false;
                    if (!utf8_param_array_is_invariant_rec(f, u->operands[1], seen, nseen, depth + 1))
                        return false;
                    break;
                case IR_BEGIN_ACCESS_OP:
                    if (u->at.number != IR_ACCESS_READ || u->result_count != 1 ||
                        !utf8_param_array_is_invariant_rec(f, u->results[0], seen, nseen, depth + 1))
                        return false;
                    break;
                case IR_STRUCT_ELEMENT_ADDR_OP:
                    if (u->result_count != 1 || !utf8_addr_only_read_rec(f, u->results[0], 0))
                        return false;
                    break;
                case IR_STRUCT_EXTRACT_OP:
                    if (u->result_count != 1 || !utf8_val_only_bitcast_read_rec(f, u->results[0], 0))
                        return false;
                    break;
                case IR_APPLY_OP:
                    if (!utf8_is_array_count_callee(u->operands[0]) &&
                        !utf8_is_array_get_callee(u->operands[0]))
                        return false;
                    break;
                default:
                    return false;
                }
            }
        }
    }
    return true;
}

static bool hoist_invariant_param_array_checks(IrModule *m, IrFunc *f, Arena *arena) {
    if (!m->cx || !m->cx->options || m->cx->options->optimize != ONE_LEVEL_SPEED) return false;
    if (f->blocks.count < 2 || f->blocks.count + 4u > 512u) return false;
    const Ty *i64_ty = ty_builtin(m->cx, "Int64");
    const Ty *i1_ty = ty_builtin(m->cx, "Int1");
    const Ty *rp_ty = ty_builtin(m->cx, "RawPointer");
    if (!i64_ty || !i1_ty || !rp_ty) return false;

    ir_preds(f);
    IrBlock *entry = f->blocks.items[0];
    if (!entry || !entry->first || entry->preds.count != 0) return false;

    Utf8HoistSite *sites = NULL;
    uint32_t n_sites = 0, cap_sites = 0;
    for (uint32_t bi = 0; bi < f->blocks.count; bi++) {
        IrBlock *bb = f->blocks.items[bi];
        if (!bb || !bb->last || bb->last->op != IR_COND_BR_OP || bb->last->at.succ_count != 2)
            continue;
        IrValue *nonnat = bb->last->operands[0];
        IrValue *bits = NULL;
        if (!utf8_is_nonnat_builtin_or(nonnat, &bits)) continue;
        IrValue *param = NULL;
        const Dcl *bf = NULL, *sf = NULL, *rf = NULL;
        if (!utf8_match_param_raw_bits_load(f, bits, &param, &bf, &sf, &rf)) continue;
        if (n_sites == cap_sites) {
            uint32_t nc = cap_sites ? cap_sites * 2u : 16u;
            Utf8HoistSite *ns = ONE_NEW_N(arena, Utf8HoistSite, nc);
            if (n_sites) memcpy(ns, sites, sizeof(Utf8HoistSite) * n_sites);
            sites = ns;
            cap_sites = nc;
        }
        sites[n_sites++] = (Utf8HoistSite){
            .bb = bb,
            .fast_bb = bb->last->at.succs[1].block,
            .root = param,
            .fld = NULL,
            .buf_fld = bf,
            .sto_fld = sf,
            .raw_fld = rf,
            .bits_v = bits,
            .nonnat_v = nonnat,
        };
    }
    if (n_sites < 2u) return false;

    bool changed = false;
    bool *done = ONE_NEW_N(arena, bool, n_sites);
    for (uint32_t si = 0; si < n_sites; si++) {
        if (done[si]) continue;
        if (f->blocks.count + 4u > 512u) break;
        IrValue *param = sites[si].root;
        uint32_t group_cnt = 0;
        for (uint32_t j = si; j < n_sites; j++) {
            if (!done[j] && sites[j].root == param) group_cnt++;
        }
        if (group_cnt < 2u) continue;
        const IrValue *seen[64];
        uint32_t nseen = 0;
        if (!utf8_param_array_is_invariant_rec(f, param, seen, &nseen, 0)) continue;

        entry = f->blocks.items[0];
        if (!entry || !entry->first || entry->preds.count != 0) break;

        IrB b = {.m = m, .f = f, .block = entry, .loc = entry->first->loc,
                 .scope = entry->first->scope, .implicit = true};
        IrBlock *entry_tail = utf8_split_block(&b, entry, entry->first);
        IrBlock *h_fast = irb_block(&b);
        IrBlock *h_slow = irb_block(&b);
        IrBlock *h_join = irb_block(&b);

        utf8_place_after(f, entry, h_fast);
        utf8_place_after(f, h_fast, h_slow);
        utf8_place_after(f, h_slow, h_join);
        utf8_place_after(f, h_join, entry_tail);

        IrValue *h_nonnat_p = irb_param(&b, h_join, i1_ty, false, IR_NONE);
        IrValue *h_base_p = irb_param(&b, h_join, rp_ty, false, IR_NONE);
        IrValue *h_cnt_p = irb_param(&b, h_join, i64_ty, false, IR_NONE);

        irb_at(&b, entry);
        IrValue *tmp = irb_inst(&b, IR_ALLOC_STACK_OP, NULL, 0,
                                &(IrAttrs){.ty = param->ty}, NULL, 0)->results[0];
        IrValue *sb = irb_inst(&b, IR_STORE_BORROW_OP,
                               (IrValue *const[]){param, tmp}, 2, NULL, NULL, 0)->results[0];
        IrValue *buf_ad = irb_inst(&b, IR_STRUCT_ELEMENT_ADDR_OP, &sb, 1,
                                   &(IrAttrs){.decl = sites[si].buf_fld}, NULL, 0)->results[0];
        IrValue *sto_ad = irb_inst(&b, IR_STRUCT_ELEMENT_ADDR_OP, &buf_ad, 1,
                                   &(IrAttrs){.decl = sites[si].sto_fld}, NULL, 0)->results[0];
        IrValue *raw_ad = irb_inst(&b, IR_STRUCT_ELEMENT_ADDR_OP, &sto_ad, 1,
                                   &(IrAttrs){.decl = sites[si].raw_fld}, NULL, 0)->results[0];
        IrValue *raw_rp = irb_inst(&b, IR_ADDRESS_TO_POINTER_OP, &raw_ad, 1, NULL, NULL, 0)->results[0];
        IrValue *bits_ad = irb_inst(&b, IR_POINTER_TO_ADDRESS_OP, &raw_rp, 1,
                                    &(IrAttrs){.ty = i64_ty}, NULL, 0)->results[0];
        IrValue *h_bits = irb_inst(&b, IR_LOAD_OP, &bits_ad, 1,
                                   &(IrAttrs){.flags = IR_F_TRIVIAL}, NULL, 0)->results[0];
        (void)irb_inst(&b, IR_END_BORROW_OP, &sb, 1, NULL, NULL, 0);
        (void)irb_inst(&b, IR_DEALLOC_STACK_OP, &tmp, 1, NULL, NULL, 0);
        IrValue *zero = irb_int(&b, i64_ty, 0);
        IrValue *tag_m = irb_int(&b, i64_ty, (int64_t)UINT64_C(0xC000000000000001));
        IrValue *masked = irb_inst(&b, IR_BUILTIN_OP, (IrValue *const[]){h_bits, tag_m}, 2,
                                   &(IrAttrs){.text = sv_from_cstr("and_Int64")}, &i64_ty, 1)->results[0];
        IrValue *is_tag = irb_inst(&b, IR_BUILTIN_OP, (IrValue *const[]){masked, zero}, 2,
                                   &(IrAttrs){.text = sv_from_cstr("cmp_ne_Int64")}, &i1_ty, 1)->results[0];
        IrValue *is_nil = irb_inst(&b, IR_BUILTIN_OP, (IrValue *const[]){h_bits, zero}, 2,
                                   &(IrAttrs){.text = sv_from_cstr("cmp_eq_Int64")}, &i1_ty, 1)->results[0];
        IrValue *h_nonnat = irb_inst(&b, IR_BUILTIN_OP, (IrValue *const[]){is_tag, is_nil}, 2,
                                     &(IrAttrs){.text = sv_from_cstr("or_Int1")}, &i1_ty, 1)->results[0];
        irb_cond_br(&b, h_nonnat, h_slow, h_fast);

        irb_at(&b, h_fast);
        IrValue *ptr_m = irb_int(&b, i64_ty, (int64_t)UINT64_C(0x0FFFFFFFFFFFFFF8));
        IrValue *ptr_i = irb_inst(&b, IR_BUILTIN_OP, (IrValue *const[]){h_bits, ptr_m}, 2,
                                  &(IrAttrs){.text = sv_from_cstr("and_Int64")}, &i64_ty, 1)->results[0];
        IrValue *base_f = irb_inst(&b, IR_BUILTIN_OP, &ptr_i, 1,
                                   &(IrAttrs){.text = sv_from_cstr("inttoptr_RawPointer")},
                                   &rp_ty, 1)->results[0];
        IrValue *off16 = irb_int(&b, i64_ty, 16);
        IrValue *cnt_rp = irb_inst(&b, IR_INDEX_RAW_POINTER_OP, (IrValue *const[]){base_f, off16}, 2,
                                   NULL, NULL, 0)->results[0];
        IrValue *cnt_ad = irb_inst(&b, IR_POINTER_TO_ADDRESS_OP, &cnt_rp, 1,
                                   &(IrAttrs){.ty = i64_ty}, NULL, 0)->results[0];
        IrValue *cnt_f = irb_inst(&b, IR_LOAD_OP, &cnt_ad, 1,
                                  &(IrAttrs){.flags = IR_F_TRIVIAL}, NULL, 0)->results[0];
        irb_br(&b, h_join, (IrValue *const[]){h_nonnat, base_f, cnt_f}, 3);

        irb_at(&b, h_slow);
        IrValue *null_p = irb_inst(&b, IR_BUILTIN_OP, &zero, 1,
                                   &(IrAttrs){.text = sv_from_cstr("inttoptr_RawPointer")},
                                   &rp_ty, 1)->results[0];
        irb_br(&b, h_join, (IrValue *const[]){h_nonnat, null_p, zero}, 3);

        irb_at(&b, h_join);
        irb_br(&b, entry_tail, NULL, 0);

        for (uint32_t j = si; j < n_sites; j++) {
            if (done[j] || sites[j].root != param) continue;
            done[j] = true;
            utf8_replace_one(f, arena, sites[j].nonnat_v, h_nonnat_p);
            IrBlock *fb = sites[j].fast_bb;
            if (!fb) continue;
            for (IrInst *it = fb->first; it; it = it->next) {
                if (it->op == IR_BUILTIN_OP && it->operand_count == 1 && it->result_count == 1 &&
                    sv_same_cstr(it->at.text, "inttoptr_RawPointer")) {
                    IrValue *pi = it->operands[0];
                    if (pi && pi->def && pi->def->op == IR_BUILTIN_OP &&
                        pi->def->operand_count == 2 &&
                        sv_same_cstr(pi->def->at.text, "and_Int64") &&
                        pi->def->operands[0] == sites[j].bits_v &&
                        utf8_is_i64_lit_eq(pi->def->operands[1], UINT64_C(0x0FFFFFFFFFFFFFF8))) {
                        utf8_replace_one(f, arena, it->results[0], h_base_p);
                    }
                }
            }
            for (IrInst *it = fb->first; it; ) {
                IrInst *next = it->next;
                if (it->op == IR_LOAD_OP && it->operand_count == 1 && it->result_count == 1 &&
                    (it->at.flags & IR_F_TRIVIAL)) {
                    IrValue *p2a = it->operands[0];
                    if (p2a && p2a->def && p2a->def->op == IR_POINTER_TO_ADDRESS_OP &&
                        p2a->def->operand_count == 1 && p2a->ty == i64_ty) {
                        IrValue *idxp = p2a->def->operands[0];
                        if (idxp && idxp->def && idxp->def->op == IR_INDEX_RAW_POINTER_OP &&
                            idxp->def->operand_count == 2 &&
                            idxp->def->operands[0] == h_base_p &&
                            utf8_is_i64_lit_eq(idxp->def->operands[1], 16)) {
                            utf8_replace_one(f, arena, it->results[0], h_cnt_p);
                            ir_remove(it);
                        }
                    }
                }
                it = next;
            }
            /* Remove dead nonnat check expression tree before trying to remove bv's load. */
            IrValue *nv = sites[j].nonnat_v;
            if (nv && nv->uses == 0 && nv->def && nv->def->op == IR_BUILTIN_OP &&
                nv->def->operand_count == 2 && nv->def->block) {
                IrInst *ni = nv->def;
                IrInst *na = ni->operands[0] ? ni->operands[0]->def : NULL;
                IrInst *nb = ni->operands[1] ? ni->operands[1]->def : NULL;
                ir_remove(ni);
                if (na && na->result_count == 1 && na->results[0]->uses == 0 &&
                    na->op == IR_BUILTIN_OP && na->block) {
                    IrInst *nm = (na->operand_count >= 1 && na->operands[0]) ? na->operands[0]->def : NULL;
                    ir_remove(na);
                    if (nm && nm->result_count == 1 && nm->results[0]->uses == 0 &&
                        nm->op == IR_BUILTIN_OP && nm->block &&
                        sv_same_cstr(nm->at.text, "and_Int64")) {
                        ir_remove(nm);
                    }
                }
                if (nb && nb->result_count == 1 && nb->results[0]->uses == 0 &&
                    nb->op == IR_BUILTIN_OP && nb->block) {
                    IrInst *nm = (nb->operand_count >= 1 && nb->operands[0]) ? nb->operands[0]->def : NULL;
                    ir_remove(nb);
                    if (nm && nm->result_count == 1 && nm->results[0]->uses == 0 &&
                        nm->op == IR_BUILTIN_OP && nm->block &&
                        sv_same_cstr(nm->at.text, "and_Int64")) {
                        ir_remove(nm);
                    }
                }
            }
            /* Clean up dead raw-bits load + temporary store_borrow if unused. */
            IrValue *bv = sites[j].bits_v;
            if (bv && bv->def && bv->def->op == IR_LOAD_OP && (bv->def->at.flags & IR_F_TRIVIAL)) {
                IrInst *ld_i = bv->def;
                IrInst *p2a = ld_i->operand_count == 1 ? ld_i->operands[0]->def : NULL;
                IrInst *a2p = (p2a && p2a->op == IR_POINTER_TO_ADDRESS_OP && p2a->operand_count == 1)
                    ? p2a->operands[0]->def : NULL;
                IrInst *raw = (a2p && a2p->op == IR_ADDRESS_TO_POINTER_OP && a2p->operand_count == 1)
                    ? a2p->operands[0]->def : NULL;
                IrInst *sto = (raw && raw->op == IR_STRUCT_ELEMENT_ADDR_OP && raw->operand_count == 1)
                    ? raw->operands[0]->def : NULL;
                IrInst *buf = (sto && sto->op == IR_STRUCT_ELEMENT_ADDR_OP && sto->operand_count == 1)
                    ? sto->operands[0]->def : NULL;
                IrInst *sb = (buf && buf->op == IR_STRUCT_ELEMENT_ADDR_OP && buf->operand_count == 1)
                    ? buf->operands[0]->def : NULL;
                if (bv->uses == 0 && sb && sb->op == IR_STRUCT_ELEMENT_ADDR_OP &&
                    buf->results[0]->uses == 1u && sto->results[0]->uses == 1u &&
                    raw->results[0]->uses == 1u && a2p->results[0]->uses == 1u &&
                    p2a->results[0]->uses == 1u) {
                    ir_remove(ld_i);
                    ir_remove(p2a);
                    ir_remove(a2p);
                    ir_remove(raw);
                    ir_remove(sto);
                    ir_remove(buf);
                    if (sb->results[0]->uses == 0) ir_remove(sb);
                    continue;
                }
                bool only_nonnat_use = (bv->uses == 0);
                if (!only_nonnat_use && ld_i->block) {
                    /* All remaining uses must be pure dead ops we already replaced. */
                    only_nonnat_use = true;
                    for (const IrInst *u = ld_i->next; u; u = u->next) {
                        for (uint32_t k = 0; k < u->operand_count; k++) {
                            if (u->operands[k] == bv) {
                                if (u->op != IR_BUILTIN_OP || u->results[0]->uses != 0)
                                    only_nonnat_use = false;
                            }
                        }
                    }
                }
                if (only_nonnat_use && sb && sb->op == IR_STORE_BORROW_OP &&
                    sb->operand_count == 2 && sb->result_count == 1) {
                    IrValue *sbv = sb->results[0];
                    IrValue *tmp = sb->operands[1];
                    /* Only remove if sbv's sole uses are buf and one end_borrow,
                     * and tmp's sole uses are sb and one dealloc_stack. */
                    IrInst *eb = NULL, *da = NULL;
                    uint32_t sb_uses = 0, tmp_uses = 0;
                    for (IrInst *it = ld_i->next; it; it = it->next) {
                        if (it->op == IR_END_BORROW_OP && it->operand_count == 1 &&
                            it->operands[0] == sbv) { eb = it; sb_uses++; }
                        if (it->op == IR_DEALLOC_STACK_OP && it->operand_count == 1 &&
                            it->operands[0] == tmp) { da = it; tmp_uses++; }
                    }
                    if (eb && da && sb_uses == 1u && tmp_uses == 1u &&
                        sbv->uses == 2u && tmp->uses == 2u &&
                        tmp->def && tmp->def->op == IR_ALLOC_STACK_OP &&
                        buf->results[0]->uses == 1u && sto->results[0]->uses == 1u &&
                        raw->results[0]->uses == 1u && a2p->results[0]->uses == 1u &&
                        p2a->results[0]->uses == 1u) {
                        /* Remove dead consumers of bv first so bv->uses == 0. */
                        for (IrInst *it = ld_i->next; it; ) {
                            IrInst *nx = it->next;
                            if (it->op == IR_BUILTIN_OP && it->result_count == 1 &&
                                it->results[0]->uses == 0) {
                                bool uses_bv = false;
                                for (uint32_t k = 0; k < it->operand_count; k++)
                                    if (it->operands[k] == bv) uses_bv = true;
                                if (uses_bv) ir_remove(it);
                            }
                            it = nx;
                        }
                        if (bv->uses == 0) {
                            ir_remove(ld_i);
                            ir_remove(p2a);
                            ir_remove(a2p);
                            ir_remove(raw);
                            ir_remove(sto);
                            ir_remove(buf);
                            ir_remove(eb);
                            ir_remove(sb);
                            ir_remove(da);
                            ir_remove(tmp->def);
                        }
                    }
                }
            }
        }
        changed = true;
    }
    if (changed) ir_preds(f);
    return changed;
}

static bool utf8_is_swift_string_ty(const Ty *ty);
static bool utf8_is_swift_uint8_ty(const Ty *ty);

/* ---- General String(decoding: Array<UInt8>, as: Unicode.UTF8.self) fast-path ---- */

static const char *const k_utf8_sym_str_decoding =
    "$sSS8decoding2asSSx_q_mtcSlRzs16_UnicodeEncodingR_8CodeUnitQy_7ElementRtzr0_lufC";
static const char *const k_utf8_sym_from_utf8_repairing =
    "$sSS18_fromUTF8RepairingySS6result_Sb11repairsMadetSRys5UInt8VGFZ";

static bool utf8_is_str_decoding_callee(const IrValue *cv) {
    return cv && cv->def && cv->def->op == IR_FUNCTION_REF_OP &&
           cv->def->at.func && cv->def->at.func->symbol &&
           strcmp(cv->def->at.func->symbol, k_utf8_sym_str_decoding) == 0;
}

static bool utf8_is_unicode_utf8_ty(OneCx *cx, const Ty *ty) {
    if (!ty || !ty_is(ty, TY_NOMINAL)) return false;
    const Dcl *d = ty_decl(ty);
    if (!d || !sv_same_cstr(d->name, "UTF8")) return false;
    const Dcl *p = dcl_nominal(cx, d->parent);
    if (!p || !sv_same_cstr(p->name, "Unicode")) return false;
    return p->parent && sv_same_cstr(p->parent->name, "Swift");
}

static bool utf8_is_u8_array_ty(const Ty *ty) {
    if (!ty || !ty_is(ty, TY_NOMINAL)) return false;
    const Dcl *d = ty_decl(ty);
    if (!d || d->kind != DCL_STRUCT || !d->parent ||
        !sv_same_cstr(d->parent->name, "Swift") || !sv_same_cstr(d->name, "Array"))
        return false;
    if (!ty->as.nominal.args || ty->as.nominal.arg_count != 1) return false;
    return utf8_is_swift_uint8_ty(ty->as.nominal.args[0]);
}

static IrFunc *utf8_get_or_make_from_utf8_repairing(IrModule *m, const Ty *str_ty) {
    IrFunc *fn = ir_find_func(m, k_utf8_sym_from_utf8_repairing);
    if (fn && fn->sig && fn->sig->param_count == 2 && fn->sig->result_count == 2) return fn;
    const Ty *rp_ty = ty_builtin(m->cx, "RawPointer");
    const Ty *i64_ty = ty_builtin(m->cx, "Int64");
    const Ty *i1_ty = ty_builtin(m->cx, "Int1");
    if (!rp_ty || !i64_ty || !i1_ty || !str_ty) return NULL;
    IrSlotTy params[2] = {
        {.ty = rp_ty, .conv = IR_IN_TRIVIAL},
        {.ty = i64_ty, .conv = IR_IN_TRIVIAL},
    };
    IrSlotTy results[2] = {
        {.ty = str_ty, .conv = IR_OUT_OWNED},
        {.ty = i1_ty, .conv = IR_OUT_TRIVIAL},
    };
    IrSig s = {
        .rep = IR_REP_THIN,
        .params = params, .param_count = 2,
        .results = results, .result_count = 2,
    };
    const IrSig *sig = ir_sig(m->cx, &s);
    if (!sig) return NULL;
    return ir_func(m, k_utf8_sym_from_utf8_repairing, IR_EXTERNAL, sig, NULL);
}

static IrValue *utf8_make_small_string(IrB *b, const Ty *str_ty, const Ty *i64_ty,
                                       IrValue *w0, IrValue *w1) {
    IrValue *stk = irb_inst(b, IR_ALLOC_STACK_OP, NULL, 0,
                            &(IrAttrs){.ty = str_ty}, NULL, 0)->results[0];
    IrValue *rp = irb_inst(b, IR_ADDRESS_TO_POINTER_OP, &stk, 1, NULL, NULL, 0)->results[0];
    IrValue *p0 = irb_inst(b, IR_POINTER_TO_ADDRESS_OP, &rp, 1,
                           &(IrAttrs){.ty = i64_ty}, NULL, 0)->results[0];
    irb_store(b, w0, p0, IR_F_TRIVIAL);
    IrValue *off8 = irb_int(b, i64_ty, 8);
    IrValue *rp1 = irb_inst(b, IR_INDEX_RAW_POINTER_OP, (IrValue *const[]){rp, off8}, 2,
                            NULL, NULL, 0)->results[0];
    IrValue *p1 = irb_inst(b, IR_POINTER_TO_ADDRESS_OP, &rp1, 1,
                           &(IrAttrs){.ty = i64_ty}, NULL, 0)->results[0];
    irb_store(b, w1, p1, IR_F_TRIVIAL);
    IrValue *sval = irb_load(b, stk, IR_F_TAKE);
    (void)irb_inst(b, IR_DEALLOC_STACK_OP, &stk, 1, NULL, NULL, 0);
    return sval;
}

static bool lower_string_decoding_utf8(IrModule *m, IrFunc *f, Arena *arena) {
    if (!m->cx || !m->cx->options || m->cx->options->optimize != ONE_LEVEL_SPEED) return false;
    if (f->blocks.count + 24u > 512u) return false;
    const Ty *i64_ty = ty_builtin(m->cx, "Int64");
    const Ty *i32_ty = ty_builtin(m->cx, "Int32");
    const Ty *i16_ty = ty_builtin(m->cx, "Int16");
    const Ty *i8_ty = ty_builtin(m->cx, "Int8");
    const Ty *i1_ty = ty_builtin(m->cx, "Int1");
    const Ty *rp_ty = ty_builtin(m->cx, "RawPointer");
    if (!i64_ty || !i32_ty || !i16_ty || !i8_ty || !i1_ty || !rp_ty) return false;

    bool changed = false;
    uint32_t skip_cap = f->block_count + 128u;
    bool *skip_bb = ONE_NEW_N(arena, bool, skip_cap);
    uint32_t rewrites = 0;

    for (uint32_t bi = 0; bi < f->blocks.count && rewrites < 16u; bi++) {
        IrBlock *bb = f->blocks.items[bi];
        if (!bb || (bb->id < skip_cap && skip_bb[bb->id])) continue;
        for (IrInst *i = bb->first; i && rewrites < 16u; ) {
            if ((i->at.flags & IR_F_IMPLICIT) || i->op != IR_APPLY_OP || i->operand_count != 4 || i->result_count != 1 ||
                !utf8_is_str_decoding_callee(i->operands[0]) || !i->next) {
                i = i->next;
                continue;
            }
            if (f->blocks.count + 24u > 512u) break;
            IrValue *arr_ad = i->operands[1];
            IrValue *enc_meta = i->operands[2];
            IrValue *orig_res = i->results[0];
            if (!arr_ad || !arr_ad->is_addr || !utf8_is_u8_array_ty(arr_ad->ty)) {
                i = i->next;
                continue;
            }
            if (!enc_meta || !enc_meta->ty || !ty_is(enc_meta->ty, TY_METATYPE) ||
                !utf8_is_unicode_utf8_ty(m->cx, enc_meta->ty->as.inner)) {
                i = i->next;
                continue;
            }
            const Ty *str_ty = orig_res->ty;
            if (!utf8_is_swift_string_ty(str_ty)) { i = i->next; continue; }
            Utf8ArrChain ch = {0};
            if (!utf8_resolve_arr_chain_ex(m->cx, f->generics, arr_ad->ty, NULL, NULL, false, &ch)) {
                i = i->next;
                continue;
            }
            IrFunc *rep_fn = utf8_get_or_make_from_utf8_repairing(m, str_ty);
            if (!rep_fn) { i = i->next; continue; }

            IrB b = {.m = m, .f = f, .block = bb, .loc = i->loc, .scope = i->scope, .implicit = true};
            IrBlock *cont_bb = utf8_split_block(&b, bb, i->next);
            IrBlock *fast_bb = irb_block(&b);
            IrBlock *empty_bb = irb_block(&b);
            IrBlock *nonempty_bb = irb_block(&b);
            IrBlock *sm_ge8_bb = irb_block(&b);
            IrBlock *sm_8_bb = irb_block(&b);
            IrBlock *sm_9_15_bb = irb_block(&b);
            IrBlock *sm_lt8_bb = irb_block(&b);
            IrBlock *sm_ge4_bb = irb_block(&b);
            IrBlock *sm_4_bb = irb_block(&b);
            IrBlock *sm_5_7_bb = irb_block(&b);
            IrBlock *sm_lt4_bb = irb_block(&b);
            IrBlock *sm_1_bb = irb_block(&b);
            IrBlock *sm_2_3_bb = irb_block(&b);
            IrBlock *sm_2_bb = irb_block(&b);
            IrBlock *sm_3_bb = irb_block(&b);
            IrBlock *sm_asc_bb = irb_block(&b);
            IrBlock *sm_done_bb = irb_block(&b);
            IrBlock *repair_bb = irb_block(&b);
            IrBlock *slow_bb = irb_block(&b);
            if (slow_bb->id < skip_cap) skip_bb[slow_bb->id] = true;

            utf8_place_after(f, bb, fast_bb);
            utf8_place_after(f, fast_bb, empty_bb);
            utf8_place_after(f, empty_bb, nonempty_bb);
            utf8_place_after(f, nonempty_bb, sm_ge8_bb);
            utf8_place_after(f, sm_ge8_bb, sm_8_bb);
            utf8_place_after(f, sm_8_bb, sm_9_15_bb);
            utf8_place_after(f, sm_9_15_bb, sm_lt8_bb);
            utf8_place_after(f, sm_lt8_bb, sm_ge4_bb);
            utf8_place_after(f, sm_ge4_bb, sm_4_bb);
            utf8_place_after(f, sm_4_bb, sm_5_7_bb);
            utf8_place_after(f, sm_5_7_bb, sm_lt4_bb);
            utf8_place_after(f, sm_lt4_bb, sm_1_bb);
            utf8_place_after(f, sm_1_bb, sm_2_3_bb);
            utf8_place_after(f, sm_2_3_bb, sm_2_bb);
            utf8_place_after(f, sm_2_bb, sm_3_bb);
            utf8_place_after(f, sm_3_bb, sm_asc_bb);
            utf8_place_after(f, sm_asc_bb, sm_done_bb);
            utf8_place_after(f, sm_done_bb, repair_bb);
            utf8_place_after(f, repair_bb, cont_bb);

            IrValue *cont_p = irb_param(&b, cont_bb, str_ty, false, IR_OWNED);
            utf8_replace_one(f, arena, orig_res, cont_p);
            IrValue *orig_callee = i->operands[0];
            IrValue *orig_str_meta = i->operands[3];
            IrAttrs orig_at = i->at;
            ir_remove(i);

            /* Native check in bb. */
            irb_at(&b, bb);
            IrValue *buf_ad = irb_inst(&b, IR_STRUCT_ELEMENT_ADDR_OP, &arr_ad, 1,
                                       &(IrAttrs){.decl = ch.buffer_field}, NULL, 0)->results[0];
            IrValue *sto_ad = irb_inst(&b, IR_STRUCT_ELEMENT_ADDR_OP, &buf_ad, 1,
                                       &(IrAttrs){.decl = ch.storage_field}, NULL, 0)->results[0];
            IrValue *raw_ad = irb_inst(&b, IR_STRUCT_ELEMENT_ADDR_OP, &sto_ad, 1,
                                       &(IrAttrs){.decl = ch.raw_field}, NULL, 0)->results[0];
            IrValue *raw_rp = irb_inst(&b, IR_ADDRESS_TO_POINTER_OP, &raw_ad, 1, NULL, NULL, 0)->results[0];
            IrValue *bits_ad = irb_inst(&b, IR_POINTER_TO_ADDRESS_OP, &raw_rp, 1,
                                        &(IrAttrs){.ty = i64_ty}, NULL, 0)->results[0];
            IrValue *bits = irb_inst(&b, IR_LOAD_OP, &bits_ad, 1,
                                     &(IrAttrs){.flags = IR_F_TRIVIAL}, NULL, 0)->results[0];
            IrValue *zero = irb_int(&b, i64_ty, 0);
            IrValue *tag_m = irb_int(&b, i64_ty, (int64_t)UINT64_C(0xC000000000000001));
            IrValue *masked = irb_inst(&b, IR_BUILTIN_OP, (IrValue *const[]){bits, tag_m}, 2,
                                       &(IrAttrs){.text = sv_from_cstr("and_Int64")}, &i64_ty, 1)->results[0];
            IrValue *is_tag = irb_inst(&b, IR_BUILTIN_OP, (IrValue *const[]){masked, zero}, 2,
                                       &(IrAttrs){.text = sv_from_cstr("cmp_ne_Int64")}, &i1_ty, 1)->results[0];
            IrValue *is_nil = irb_inst(&b, IR_BUILTIN_OP, (IrValue *const[]){bits, zero}, 2,
                                       &(IrAttrs){.text = sv_from_cstr("cmp_eq_Int64")}, &i1_ty, 1)->results[0];
            IrValue *nonnat = irb_inst(&b, IR_BUILTIN_OP, (IrValue *const[]){is_tag, is_nil}, 2,
                                       &(IrAttrs){.text = sv_from_cstr("or_Int1")}, &i1_ty, 1)->results[0];
            irb_cond_br(&b, nonnat, slow_bb, fast_bb);

            /* fast_bb: extract base and count. */
            irb_at(&b, fast_bb);
            IrValue *ptr_m = irb_int(&b, i64_ty, (int64_t)UINT64_C(0x0FFFFFFFFFFFFFF8));
            IrValue *ptr_i = irb_inst(&b, IR_BUILTIN_OP, (IrValue *const[]){bits, ptr_m}, 2,
                                      &(IrAttrs){.text = sv_from_cstr("and_Int64")}, &i64_ty, 1)->results[0];
            IrValue *base_p = irb_inst(&b, IR_BUILTIN_OP, &ptr_i, 1,
                                       &(IrAttrs){.text = sv_from_cstr("inttoptr_RawPointer")},
                                       &rp_ty, 1)->results[0];
            IrValue *off16 = irb_int(&b, i64_ty, 16);
            IrValue *cnt_rp = irb_inst(&b, IR_INDEX_RAW_POINTER_OP, (IrValue *const[]){base_p, off16}, 2,
                                       NULL, NULL, 0)->results[0];
            IrValue *cnt_ad = irb_inst(&b, IR_POINTER_TO_ADDRESS_OP, &cnt_rp, 1,
                                       &(IrAttrs){.ty = i64_ty}, NULL, 0)->results[0];
            IrValue *cnt_v = irb_inst(&b, IR_LOAD_OP, &cnt_ad, 1,
                                      &(IrAttrs){.flags = IR_F_TRIVIAL}, NULL, 0)->results[0];
            IrValue *is_empty = irb_inst(&b, IR_BUILTIN_OP, (IrValue *const[]){cnt_v, zero}, 2,
                                         &(IrAttrs){.text = sv_from_cstr("cmp_eq_Int64")}, &i1_ty, 1)->results[0];
            irb_cond_br(&b, is_empty, empty_bb, nonempty_bb);

            /* empty_bb: return immortal empty String without heap alloc. */
            irb_at(&b, empty_bb);
            IrValue *empty_w1 = irb_int(&b, i64_ty, (int64_t)UINT64_C(0xE000000000000000));
            IrValue *empty_s = utf8_make_small_string(&b, str_ty, i64_ty, zero, empty_w1);
            irb_inst(&b, IR_DESTROY_ADDR_OP, &arr_ad, 1, NULL, NULL, 0);
            irb_br(&b, cont_bb, &empty_s, 1);

            /* nonempty_bb: compute data_rp, check cnt <= 15 for loop-free small ASCII pack. */
            irb_at(&b, nonempty_bb);
            IrValue *off32 = irb_int(&b, i64_ty, 32);
            IrValue *data_rp = irb_inst(&b, IR_INDEX_RAW_POINTER_OP, (IrValue *const[]){base_p, off32}, 2,
                                        NULL, NULL, 0)->results[0];
            IrValue *c15 = irb_int(&b, i64_ty, 15);
            IrValue *is_sm = irb_inst(&b, IR_BUILTIN_OP, (IrValue *const[]){cnt_v, c15}, 2,
                                      &(IrAttrs){.text = sv_from_cstr("cmp_ule_Int64")}, &i1_ty, 1)->results[0];
            IrValue *c8 = irb_int(&b, i64_ty, 8);
            IrBlock *sm_disp_bb = irb_block(&b);
            utf8_place_after(f, nonempty_bb, sm_disp_bb);
            irb_cond_br(&b, is_sm, sm_disp_bb, repair_bb);

            /* sm_disp_bb: branch on cnt >= 8 vs 1..7 (strictly in-bounds overlapping loads). */
            irb_at(&b, sm_disp_bb);
            IrValue *ge8 = irb_inst(&b, IR_BUILTIN_OP, (IrValue *const[]){cnt_v, c8}, 2,
                                    &(IrAttrs){.text = sv_from_cstr("cmp_uge_Int64")}, &i1_ty, 1)->results[0];
            irb_cond_br(&b, ge8, sm_ge8_bb, sm_lt8_bb);

            /* sm_asc_bb(%w0, %w1, %chk): single high-bit ASCII check across all loaded bytes. */
            IrValue *aw0 = irb_param(&b, sm_asc_bb, i64_ty, false, IR_NONE);
            IrValue *aw1 = irb_param(&b, sm_asc_bb, i64_ty, false, IR_NONE);
            IrValue *achk = irb_param(&b, sm_asc_bb, i64_ty, false, IR_NONE);
            irb_at(&b, sm_asc_bb);
            IrValue *hi_bits = irb_int(&b, i64_ty, (int64_t)UINT64_C(0x8080808080808080));
            IrValue *nonasc_b = irb_inst(&b, IR_BUILTIN_OP, (IrValue *const[]){achk, hi_bits}, 2,
                                         &(IrAttrs){.text = sv_from_cstr("and_Int64")}, &i64_ty, 1)->results[0];
            IrValue *nonasc = irb_inst(&b, IR_BUILTIN_OP, (IrValue *const[]){nonasc_b, zero}, 2,
                                       &(IrAttrs){.text = sv_from_cstr("cmp_ne_Int64")}, &i1_ty, 1)->results[0];
            irb_cond_br(&b, nonasc, repair_bb, sm_done_bb);

            /* sm_ge8_bb: cnt in 8..15. Load first 8 bytes directly. */
            irb_at(&b, sm_ge8_bb);
            IrValue *g8_ad = irb_inst(&b, IR_POINTER_TO_ADDRESS_OP, &data_rp, 1,
                                      &(IrAttrs){.ty = i64_ty}, NULL, 0)->results[0];
            IrValue *g8_w0 = irb_inst(&b, IR_LOAD_OP, &g8_ad, 1,
                                      &(IrAttrs){.flags = IR_F_TRIVIAL}, NULL, 0)->results[0];
            IrValue *eq8 = irb_inst(&b, IR_BUILTIN_OP, (IrValue *const[]){cnt_v, c8}, 2,
                                    &(IrAttrs){.text = sv_from_cstr("cmp_eq_Int64")}, &i1_ty, 1)->results[0];
            irb_cond_br(&b, eq8, sm_8_bb, sm_9_15_bb);

            irb_at(&b, sm_8_bb);
            irb_br(&b, sm_asc_bb, (IrValue *const[]){g8_w0, zero, g8_w0}, 3);

            /* sm_9_15_bb: overlapping tail load at data_rp + (cnt - 8), shift right by (16 - cnt) * 8. */
            irb_at(&b, sm_9_15_bb);
            IrValue *t_off = irb_inst(&b, IR_BUILTIN_OP, (IrValue *const[]){cnt_v, c8}, 2,
                                      &(IrAttrs){.text = sv_from_cstr("sub_Int64")}, &i64_ty, 1)->results[0];
            IrValue *t_rp = irb_inst(&b, IR_INDEX_RAW_POINTER_OP, (IrValue *const[]){data_rp, t_off}, 2,
                                     NULL, NULL, 0)->results[0];
            IrValue *t_ad = irb_inst(&b, IR_POINTER_TO_ADDRESS_OP, &t_rp, 1,
                                     &(IrAttrs){.ty = i64_ty}, NULL, 0)->results[0];
            IrValue *tail_v = irb_inst(&b, IR_LOAD_OP, &t_ad, 1,
                                       &(IrAttrs){.flags = IR_F_TRIVIAL}, NULL, 0)->results[0];
            IrValue *c16 = irb_int(&b, i64_ty, 16);
            IrValue *rem8 = irb_inst(&b, IR_BUILTIN_OP, (IrValue *const[]){c16, cnt_v}, 2,
                                     &(IrAttrs){.text = sv_from_cstr("sub_Int64")}, &i64_ty, 1)->results[0];
            IrValue *c3 = irb_int(&b, i64_ty, 3);
            IrValue *sh8 = irb_inst(&b, IR_BUILTIN_OP, (IrValue *const[]){rem8, c3}, 2,
                                    &(IrAttrs){.text = sv_from_cstr("shl_Int64")}, &i64_ty, 1)->results[0];
            IrValue *g8_w1 = irb_inst(&b, IR_BUILTIN_OP, (IrValue *const[]){tail_v, sh8}, 2,
                                      &(IrAttrs){.text = sv_from_cstr("lshr_Int64")}, &i64_ty, 1)->results[0];
            IrValue *g8_chk = irb_inst(&b, IR_BUILTIN_OP, (IrValue *const[]){g8_w0, tail_v}, 2,
                                       &(IrAttrs){.text = sv_from_cstr("or_Int64")}, &i64_ty, 1)->results[0];
            irb_br(&b, sm_asc_bb, (IrValue *const[]){g8_w0, g8_w1, g8_chk}, 3);

            /* sm_lt8_bb: cnt in 1..7. */
            irb_at(&b, sm_lt8_bb);
            IrValue *c4 = irb_int(&b, i64_ty, 4);
            IrValue *ge4 = irb_inst(&b, IR_BUILTIN_OP, (IrValue *const[]){cnt_v, c4}, 2,
                                    &(IrAttrs){.text = sv_from_cstr("cmp_uge_Int64")}, &i1_ty, 1)->results[0];
            irb_cond_br(&b, ge4, sm_ge4_bb, sm_lt4_bb);

            /* sm_ge4_bb: cnt in 4..7. */
            irb_at(&b, sm_ge4_bb);
            IrValue *lo32_ad = irb_inst(&b, IR_POINTER_TO_ADDRESS_OP, &data_rp, 1,
                                        &(IrAttrs){.ty = i32_ty}, NULL, 0)->results[0];
            IrValue *lo32_v = irb_inst(&b, IR_LOAD_OP, &lo32_ad, 1,
                                       &(IrAttrs){.flags = IR_F_TRIVIAL}, NULL, 0)->results[0];
            IrValue *lo32_64 = irb_inst(&b, IR_BUILTIN_OP, &lo32_v, 1,
                                        &(IrAttrs){.text = sv_from_cstr("zext_Int32_Int64")}, &i64_ty, 1)->results[0];
            IrValue *eq4 = irb_inst(&b, IR_BUILTIN_OP, (IrValue *const[]){cnt_v, c4}, 2,
                                    &(IrAttrs){.text = sv_from_cstr("cmp_eq_Int64")}, &i1_ty, 1)->results[0];
            irb_cond_br(&b, eq4, sm_4_bb, sm_5_7_bb);

            irb_at(&b, sm_4_bb);
            irb_br(&b, sm_asc_bb, (IrValue *const[]){lo32_64, zero, lo32_64}, 3);

            /* sm_5_7_bb: overlapping tail 4-byte load at data_rp + (cnt - 4). */
            irb_at(&b, sm_5_7_bb);
            IrValue *h_off = irb_inst(&b, IR_BUILTIN_OP, (IrValue *const[]){cnt_v, c4}, 2,
                                      &(IrAttrs){.text = sv_from_cstr("sub_Int64")}, &i64_ty, 1)->results[0];
            IrValue *h_rp = irb_inst(&b, IR_INDEX_RAW_POINTER_OP, (IrValue *const[]){data_rp, h_off}, 2,
                                     NULL, NULL, 0)->results[0];
            IrValue *h_ad = irb_inst(&b, IR_POINTER_TO_ADDRESS_OP, &h_rp, 1,
                                     &(IrAttrs){.ty = i32_ty}, NULL, 0)->results[0];
            IrValue *hi32_v = irb_inst(&b, IR_LOAD_OP, &h_ad, 1,
                                       &(IrAttrs){.flags = IR_F_TRIVIAL}, NULL, 0)->results[0];
            IrValue *hi32_64 = irb_inst(&b, IR_BUILTIN_OP, &hi32_v, 1,
                                        &(IrAttrs){.text = sv_from_cstr("zext_Int32_Int64")}, &i64_ty, 1)->results[0];
            IrValue *rem4 = irb_inst(&b, IR_BUILTIN_OP, (IrValue *const[]){c8, cnt_v}, 2,
                                     &(IrAttrs){.text = sv_from_cstr("sub_Int64")}, &i64_ty, 1)->results[0];
            IrValue *c3_57 = irb_int(&b, i64_ty, 3);
            IrValue *sh4 = irb_inst(&b, IR_BUILTIN_OP, (IrValue *const[]){rem4, c3_57}, 2,
                                    &(IrAttrs){.text = sv_from_cstr("shl_Int64")}, &i64_ty, 1)->results[0];
            IrValue *hi_trim = irb_inst(&b, IR_BUILTIN_OP, (IrValue *const[]){hi32_64, sh4}, 2,
                                        &(IrAttrs){.text = sv_from_cstr("lshr_Int64")}, &i64_ty, 1)->results[0];
            IrValue *c32 = irb_int(&b, i64_ty, 32);
            IrValue *hi_up = irb_inst(&b, IR_BUILTIN_OP, (IrValue *const[]){hi_trim, c32}, 2,
                                      &(IrAttrs){.text = sv_from_cstr("shl_Int64")}, &i64_ty, 1)->results[0];
            IrValue *w0_57 = irb_inst(&b, IR_BUILTIN_OP, (IrValue *const[]){lo32_64, hi_up}, 2,
                                      &(IrAttrs){.text = sv_from_cstr("or_Int64")}, &i64_ty, 1)->results[0];
            irb_br(&b, sm_asc_bb, (IrValue *const[]){w0_57, zero, w0_57}, 3);

            /* sm_lt4_bb: cnt in 1..3. */
            irb_at(&b, sm_lt4_bb);
            IrValue *c1 = irb_int(&b, i64_ty, 1);
            IrValue *eq1 = irb_inst(&b, IR_BUILTIN_OP, (IrValue *const[]){cnt_v, c1}, 2,
                                    &(IrAttrs){.text = sv_from_cstr("cmp_eq_Int64")}, &i1_ty, 1)->results[0];
            irb_cond_br(&b, eq1, sm_1_bb, sm_2_3_bb);

            irb_at(&b, sm_1_bb);
            IrValue *b0_ad = irb_inst(&b, IR_POINTER_TO_ADDRESS_OP, &data_rp, 1,
                                      &(IrAttrs){.ty = i8_ty}, NULL, 0)->results[0];
            IrValue *b0_v = irb_inst(&b, IR_LOAD_OP, &b0_ad, 1,
                                     &(IrAttrs){.flags = IR_F_TRIVIAL}, NULL, 0)->results[0];
            IrValue *b0_64 = irb_inst(&b, IR_BUILTIN_OP, &b0_v, 1,
                                      &(IrAttrs){.text = sv_from_cstr("zext_Int8_Int64")}, &i64_ty, 1)->results[0];
            irb_br(&b, sm_asc_bb, (IrValue *const[]){b0_64, zero, b0_64}, 3);

            irb_at(&b, sm_2_3_bb);
            IrValue *lo16_ad = irb_inst(&b, IR_POINTER_TO_ADDRESS_OP, &data_rp, 1,
                                        &(IrAttrs){.ty = i16_ty}, NULL, 0)->results[0];
            IrValue *lo16_v = irb_inst(&b, IR_LOAD_OP, &lo16_ad, 1,
                                       &(IrAttrs){.flags = IR_F_TRIVIAL}, NULL, 0)->results[0];
            IrValue *lo16_64 = irb_inst(&b, IR_BUILTIN_OP, &lo16_v, 1,
                                        &(IrAttrs){.text = sv_from_cstr("zext_Int16_Int64")}, &i64_ty, 1)->results[0];
            IrValue *c2 = irb_int(&b, i64_ty, 2);
            IrValue *eq2 = irb_inst(&b, IR_BUILTIN_OP, (IrValue *const[]){cnt_v, c2}, 2,
                                    &(IrAttrs){.text = sv_from_cstr("cmp_eq_Int64")}, &i1_ty, 1)->results[0];
            irb_cond_br(&b, eq2, sm_2_bb, sm_3_bb);

            irb_at(&b, sm_2_bb);
            irb_br(&b, sm_asc_bb, (IrValue *const[]){lo16_64, zero, lo16_64}, 3);

            irb_at(&b, sm_3_bb);
            IrValue *b2_rp = irb_inst(&b, IR_INDEX_RAW_POINTER_OP, (IrValue *const[]){data_rp, c2}, 2,
                                      NULL, NULL, 0)->results[0];
            IrValue *b2_ad = irb_inst(&b, IR_POINTER_TO_ADDRESS_OP, &b2_rp, 1,
                                      &(IrAttrs){.ty = i8_ty}, NULL, 0)->results[0];
            IrValue *b2_v = irb_inst(&b, IR_LOAD_OP, &b2_ad, 1,
                                     &(IrAttrs){.flags = IR_F_TRIVIAL}, NULL, 0)->results[0];
            IrValue *b2_64 = irb_inst(&b, IR_BUILTIN_OP, &b2_v, 1,
                                      &(IrAttrs){.text = sv_from_cstr("zext_Int8_Int64")}, &i64_ty, 1)->results[0];
            IrValue *c16_3 = irb_int(&b, i64_ty, 16);
            IrValue *b2_sh = irb_inst(&b, IR_BUILTIN_OP, (IrValue *const[]){b2_64, c16_3}, 2,
                                      &(IrAttrs){.text = sv_from_cstr("shl_Int64")}, &i64_ty, 1)->results[0];
            IrValue *w0_3 = irb_inst(&b, IR_BUILTIN_OP, (IrValue *const[]){lo16_64, b2_sh}, 2,
                                     &(IrAttrs){.text = sv_from_cstr("or_Int64")}, &i64_ty, 1)->results[0];
            irb_br(&b, sm_asc_bb, (IrValue *const[]){w0_3, zero, w0_3}, 3);

            /* sm_done_bb: tag w1 with 0xE0 | cnt in top byte and destroy arr_ad. */
            irb_at(&b, sm_done_bb);
            IrValue *c_e0 = irb_int(&b, i64_ty, 0xE0);
            IrValue *c_56 = irb_int(&b, i64_ty, 56);
            IrValue *tag_b = irb_inst(&b, IR_BUILTIN_OP, (IrValue *const[]){cnt_v, c_e0}, 2,
                                      &(IrAttrs){.text = sv_from_cstr("or_Int64")}, &i64_ty, 1)->results[0];
            IrValue *tag_hi = irb_inst(&b, IR_BUILTIN_OP, (IrValue *const[]){tag_b, c_56}, 2,
                                       &(IrAttrs){.text = sv_from_cstr("shl_Int64")}, &i64_ty, 1)->results[0];
            IrValue *fw1 = irb_inst(&b, IR_BUILTIN_OP, (IrValue *const[]){aw1, tag_hi}, 2,
                                    &(IrAttrs){.text = sv_from_cstr("or_Int64")}, &i64_ty, 1)->results[0];
            IrValue *sm_s = utf8_make_small_string(&b, str_ty, i64_ty, aw0, fw1);
            irb_inst(&b, IR_DESTROY_ADDR_OP, &arr_ad, 1, NULL, NULL, 0);
            irb_br(&b, cont_bb, &sm_s, 1);

            /* repair_bb: direct call to String._fromUTF8Repairing(data_rp, cnt_v). */
            irb_at(&b, repair_bb);
            IrValue *rfn = irb_inst(&b, IR_FUNCTION_REF_OP, NULL, 0,
                                    &(IrAttrs){.func = rep_fn}, NULL, 0)->results[0];
            IrInst *rap = irb_inst(&b, IR_APPLY_OP, (IrValue *const[]){rfn, data_rp, cnt_v}, 3,
                                   NULL, NULL, 0);
            IrValue *rep_s = rap->results[0];
            irb_inst(&b, IR_DESTROY_ADDR_OP, &arr_ad, 1, NULL, NULL, 0);
            irb_br(&b, cont_bb, &rep_s, 1);

            /* slow_bb: original String(decoding:as:) consumes arr_ad. */
            irb_at(&b, slow_bb);
            IrValue *sops[4] = {orig_callee, arr_ad, enc_meta, orig_str_meta};
            IrInst *sap = irb_inst(&b, IR_APPLY_OP, sops, 4, &orig_at, NULL, 0);
            sap->at.flags |= IR_F_IMPLICIT;
            IrValue *sres = sap->results[0];
            irb_br(&b, cont_bb, &sres, 1);

            changed = true;
            rewrites++;
            break;
        }
    }
    if (changed) ir_preds(f);
    return changed;
}

/* ---- General DefaultStringInterpolation literal/Int/String stack-buffer lowering ---- */

#define UTF8_INTERP_BUF_CAP 256
#define UTF8_INTERP_MAX_SEGS 32

typedef enum Utf8InterpSegKind {
    UTF8_ISEG_LIT = 0,
    UTF8_ISEG_INT,
    UTF8_ISEG_STR,
} Utf8InterpSegKind;

typedef struct Utf8InterpSeg {
    Utf8InterpSegKind kind;
    StrView lit;
    IrValue *val;
    IrInst *string_use;
    IrInst *move_insts[10];
    uint32_t move_count;
} Utf8InterpSeg;

/* A string projected from a temporary can lose its owner between the
 * append and the final call. Keep a copy at the original use unless it
 * is a borrowed argument or an owned value with no intervening use. */
static void keep_interp_string(IrFunc *f, Utf8InterpSeg *seg, IrInst *end, IrInst *join) {
    IrValue *v = seg->val;
    IrInst *use = seg->string_use;
    if (v->own == IR_GUARANTEED && !v->def && v->block == f->blocks.items[0]) return;
    if (v->own == IR_OWNED) {
        bool used = false;
        for (const IrInst *i = use->next; i && i != end && !used; i = i->next)
            for (uint32_t k = 0; k < i->operand_count; k++) used |= i->operands[k] == v;
        if (!used) return;
    }
    IrValue *copy = ir_insert_before(use, IR_COPY_VALUE_OP, &v, 1, NULL, NULL, 0)->results[0];
    v->uses--;
    use->operands[0] = seg->val = copy;
    copy->uses++;
    ir_insert_before(join, IR_DESTROY_VALUE_OP, &copy, 1, NULL, NULL, 0);
}

static bool utf8_is_func_sym(const IrValue *cv, const char *sym) {
    return cv && cv->def && cv->def->op == IR_FUNCTION_REF_OP &&
           cv->def->at.func && cv->def->at.func->symbol &&
           strcmp(cv->def->at.func->symbol, sym) == 0;
}

static bool utf8_is_default_interp_ty(const Ty *ty) {
    if (!ty || !ty_is(ty, TY_NOMINAL)) return false;
    const Dcl *d = ty_decl(ty);
    return d && d->kind == DCL_STRUCT && d->parent &&
           sv_same_cstr(d->parent->name, "Swift") &&
           sv_same_cstr(d->name, "DefaultStringInterpolation");
}

static const Ty *utf8_make_i64_array_tuple(OneCx *cx, const Ty *i64_ty, uint32_t n) {
    TyElem *elems = ONE_NEW_N(cx->arena, TyElem, n);
    for (uint32_t k = 0; k < n; k++) elems[k] = (TyElem){.type = i64_ty};
    return ty_tuple(cx, elems, n);
}

static void utf8_emit_buf_store_byte(IrB *b, IrValue *buf_rp, IrValue *pos,
                                     const Ty *i8_ty, IrValue *byte_i8) {
    IrValue *dst_rp = irb_inst(b, IR_INDEX_RAW_POINTER_OP, (IrValue *const[]){buf_rp, pos}, 2,
                               NULL, NULL, 0)->results[0];
    IrValue *dst_ad = irb_inst(b, IR_POINTER_TO_ADDRESS_OP, &dst_rp, 1,
                               &(IrAttrs){.ty = i8_ty}, NULL, 0)->results[0];
    irb_store(b, byte_i8, dst_ad, IR_F_TRIVIAL);
}

static void utf8_emit_interp_copy_loop(IrB *b, IrValue *buf_rp, IrValue *pos_slot,
                                       IrValue *src_rp, IrValue *len_v,
                                       IrBlock *after_place,
                                       const Ty *i64_ty, const Ty *i8_ty, const Ty *i1_ty) {
    IrBlock *hdr = irb_block(b);
    IrBlock *body = irb_block(b);
    IrBlock *done = irb_block(b);
    utf8_place_after(b->f, after_place, hdr);
    utf8_place_after(b->f, hdr, body);
    utf8_place_after(b->f, body, done);

    IrValue *zero = irb_int(b, i64_ty, 0);
    IrValue *one = irb_int(b, i64_ty, 1);
    IrValue *base_pos = irb_load(b, pos_slot, IR_F_TRIVIAL);
    irb_br(b, hdr, &zero, 1);

    IrValue *idx = irb_param(b, hdr, i64_ty, false, IR_NONE);
    irb_at(b, hdr);
    IrValue *more = irb_inst(b, IR_BUILTIN_OP, (IrValue *const[]){idx, len_v}, 2,
                             &(IrAttrs){.text = sv_from_cstr("cmp_slt_Int64")}, &i1_ty, 1)->results[0];
    irb_cond_br(b, more, body, done);

    irb_at(b, body);
    IrValue *srp = irb_inst(b, IR_INDEX_RAW_POINTER_OP, (IrValue *const[]){src_rp, idx}, 2,
                            NULL, NULL, 0)->results[0];
    IrValue *sad = irb_inst(b, IR_POINTER_TO_ADDRESS_OP, &srp, 1,
                            &(IrAttrs){.ty = i8_ty}, NULL, 0)->results[0];
    IrValue *bv = irb_load(b, sad, IR_F_TRIVIAL);
    IrValue *didx = irb_inst(b, IR_BUILTIN_OP, (IrValue *const[]){base_pos, idx}, 2,
                             &(IrAttrs){.text = sv_from_cstr("add_Int64")}, &i64_ty, 1)->results[0];
    utf8_emit_buf_store_byte(b, buf_rp, didx, i8_ty, bv);
    IrValue *nidx = irb_inst(b, IR_BUILTIN_OP, (IrValue *const[]){idx, one}, 2,
                             &(IrAttrs){.text = sv_from_cstr("add_Int64")}, &i64_ty, 1)->results[0];
    irb_br(b, hdr, &nidx, 1);

    irb_at(b, done);
    IrValue *npos = irb_inst(b, IR_BUILTIN_OP, (IrValue *const[]){base_pos, len_v}, 2,
                             &(IrAttrs){.text = sv_from_cstr("add_Int64")}, &i64_ty, 1)->results[0];
    irb_store(b, npos, pos_slot, IR_F_TRIVIAL);
    b->block = done;
}

static bool lower_default_string_interp(IrModule *m, IrFunc *f, Arena *arena) {
    if (!m->cx || !m->cx->options || m->cx->options->optimize != ONE_LEVEL_SPEED) return false;
    if (f->blocks.count + 64u > 512u) return false;
    const Ty *i64_ty = ty_builtin(m->cx, "Int64");
    const Ty *i8_ty = ty_builtin(m->cx, "Int8");
    const Ty *i1_ty = ty_builtin(m->cx, "Int1");
    const Ty *rp_ty = ty_builtin(m->cx, "RawPointer");
    if (!i64_ty || !i8_ty || !i1_ty || !rp_ty) return false;

    bool changed = false;
    for (uint32_t bi = 0; bi < f->blocks.count; bi++) {
        IrBlock *bb = f->blocks.items[bi];
        if (!bb || f->blocks.count + 64u > 512u) continue;
        for (IrInst *ia = bb->first; ia; ia = ia->next) {
            if ((ia->at.flags & IR_F_IMPLICIT) || ia->op != IR_ALLOC_STACK_OP || ia->result_count != 1) continue;
            IrValue *slot = ia->results[0];
            if (!utf8_is_default_interp_ty(slot->ty)) continue;

            /* Verify every use of slot is in bb and follows the exact init/append/finalize shape. */
            bool ok = true;
            IrInst *init_store = NULL, *init_ap = NULL, *final_begin = NULL, *final_ld = NULL,
                   *final_end = NULL, *final_ap = NULL, *final_dest = NULL, *final_dealloc = NULL;
            Utf8InterpSeg segs[UTF8_INTERP_MAX_SEGS];
            uint32_t n_segs = 0;
            const Ty *str_ty = NULL;
            const Dcl *int_val_fld = NULL;

            for (IrInst *it = ia->next; it && ok; it = it->next) {
                bool uses_slot = false;
                for (uint32_t k = 0; k < it->operand_count; k++) {
                    if (it->operands[k] == slot) { uses_slot = true; break; }
                }
                if (!uses_slot) continue;
                if (it->op == IR_STORE_OP && !init_store && (it->at.flags & IR_F_INIT) &&
                    it->operand_count == 2 && it->operands[1] == slot) {
                    IrValue *iv = it->operands[0];
                    if (iv && iv->def && iv->def->op == IR_APPLY_OP &&
                        iv->def->block == bb && iv->def->operand_count == 4 &&
                        utf8_is_func_sym(iv->def->operands[0],
                            "$ss26DefaultStringInterpolationV15literalCapacity18interpolationCountABSi_SitcfC")) {
                        init_ap = iv->def;
                        init_store = it;
                    } else {
                        ok = false;
                    }
                } else if (it->op == IR_BEGIN_ACCESS_OP && init_store && !final_ld &&
                           it->at.number == IR_ACCESS_MODIFY && it->result_count == 1 &&
                           n_segs < UTF8_INTERP_MAX_SEGS) {
                    IrValue *acc = it->results[0];
                    /* Expect end_access in bb with exactly one append apply using acc. */
                    IrInst *ap = NULL, *end_a = NULL;
                    for (IrInst *u = it->next; u; u = u->next) {
                        for (uint32_t k = 0; k < u->operand_count; k++) {
                            if (u->operands[k] != acc) continue;
                            if (u->op == IR_END_ACCESS_OP) end_a = u;
                            else if (u->op == IR_APPLY_OP && !ap) ap = u;
                            else ok = false;
                        }
                        if (end_a || !ok) break;
                    }
                    if (!ok || !ap || !end_a || ap->result_count != 0) { ok = false; break; }
                    Utf8InterpSeg *sg = &segs[n_segs];
                    memset(sg, 0, sizeof(*sg));
                    sg->move_insts[sg->move_count++] = it;

                    if (ap->operand_count == 3 && ap->operands[2] == acc &&
                        utf8_is_func_sym(ap->operands[0],
                            "$ss26DefaultStringInterpolationV13appendLiteralyySSF")) {
                        IrValue *ls = ap->operands[1];
                        if (!ls || !ls->def || ls->def->op != IR_APPLY_OP ||
                            ls->def->block != bb || ls->def->operand_count != 5 ||
                            !utf8_is_func_sym(ls->def->operands[0],
                                "$sSS21_builtinStringLiteral17utf8CodeUnitCount7isASCIISSBp_BwBi1_tcfC")) {
                            ok = false;
                            break;
                        }
                        IrValue *lit_v = ls->def->operands[1];
                        IrValue *len_v = ls->def->operands[2];
                        uint64_t lit_len = 0;
                        if (!lit_v || !lit_v->def || lit_v->def->op != IR_STRING_LITERAL_OP ||
                            !get_int_lit(len_v, &lit_len) || lit_len != lit_v->def->at.text.len ||
                            lit_len > UTF8_INTERP_BUF_CAP) {
                            ok = false;
                            break;
                        }
                        /* Find destroy_value %ls right after end_a. */
                        IrInst *dest_ls = end_a->next;
                        if (!dest_ls || dest_ls->op != IR_DESTROY_VALUE_OP ||
                            dest_ls->operand_count != 1 || dest_ls->operands[0] != ls) {
                            ok = false;
                            break;
                        }
                        if (!str_ty) str_ty = ls->ty;
                        if (ls->uses != 2u) { ok = false; break; }
                        sg->kind = UTF8_ISEG_LIT;
                        sg->lit = lit_v->def->at.text;
                        sg->move_insts[sg->move_count++] = ls->def;
                        sg->move_insts[sg->move_count++] = ap;
                        sg->move_insts[sg->move_count++] = end_a;
                        sg->move_insts[sg->move_count++] = dest_ls;
                        n_segs++;
                    } else if (ap->operand_count == 3 && ap->operands[2] == acc &&
                               utf8_is_func_sym(ap->operands[0],
                                   "$ss26DefaultStringInterpolationV06appendC0yyxs06CustomB11ConvertibleRzlF")) {
                        IrValue *tmp = ap->operands[1];
                        if (!tmp || !tmp->def || tmp->def->op != IR_ALLOC_STACK_OP ||
                            tmp->def->block != bb || !is_swift_int_ty(tmp->ty)) {
                            ok = false;
                            break;
                        }
                        IrInst *st = tmp->def->next;
                        IrInst *da = ap->next;
                        if (!st || st->op != IR_STORE_OP || st->operand_count != 2 ||
                            st->operands[1] != tmp || !(st->at.flags & IR_F_TRIVIAL) ||
                            !da || da->op != IR_DEALLOC_STACK_OP || da->operands[0] != tmp ||
                            da->next != end_a) {
                            ok = false;
                            break;
                        }
                        if (!int_val_fld) {
                            int_val_fld = utf8_find_field(m->cx, tmp->ty, "_value");
                            if (!int_val_fld || ty_of_member(m->cx, tmp->ty, int_val_fld, f->generics) != i64_ty) {
                                ok = false;
                                break;
                            }
                        }
                        sg->kind = UTF8_ISEG_INT;
                        sg->val = st->operands[0];
                        sg->move_insts[sg->move_count++] = tmp->def;
                        sg->move_insts[sg->move_count++] = st;
                        sg->move_insts[sg->move_count++] = ap;
                        sg->move_insts[sg->move_count++] = da;
                        sg->move_insts[sg->move_count++] = end_a;
                        n_segs++;
                    } else if (ap->operand_count == 3 && ap->operands[2] == acc &&
                               utf8_is_func_sym(ap->operands[0],
                                   "$ss26DefaultStringInterpolationV06appendC0yyxs06CustomB11ConvertibleRzs20TextOutputStreamableRzlF")) {
                        IrValue *arg_ad = ap->operands[1];
                        if (arg_ad && arg_ad->def && arg_ad->def->op == IR_STORE_BORROW_OP &&
                            arg_ad->def->block == bb && arg_ad->def->operand_count == 2 &&
                            utf8_is_swift_string_ty(arg_ad->ty)) {
                            IrInst *sb = arg_ad->def;
                            IrValue *tmp = sb->operands[1];
                            IrInst *eb = ap->next;
                            IrInst *da = eb ? eb->next : NULL;
                            if (!tmp || !tmp->def || tmp->def->op != IR_ALLOC_STACK_OP ||
                                tmp->def->next != sb ||
                                !eb || eb->op != IR_END_BORROW_OP || eb->operands[0] != arg_ad ||
                                !da || da->op != IR_DEALLOC_STACK_OP || da->operands[0] != tmp ||
                                da->next != end_a) {
                                ok = false;
                                break;
                            }
                            if (!str_ty) str_ty = arg_ad->ty;
                            sg->kind = UTF8_ISEG_STR;
                            sg->val = sb->operands[0];
                            sg->string_use = sb;
                            sg->move_insts[sg->move_count++] = tmp->def;
                            sg->move_insts[sg->move_count++] = sb;
                            sg->move_insts[sg->move_count++] = ap;
                            sg->move_insts[sg->move_count++] = eb;
                            sg->move_insts[sg->move_count++] = da;
                            sg->move_insts[sg->move_count++] = end_a;
                            n_segs++;
                        } else {
                            IrValue *tmp = arg_ad;
                            if (!tmp || !tmp->def || tmp->def->op != IR_ALLOC_STACK_OP ||
                                tmp->def->block != bb || !utf8_is_swift_string_ty(tmp->ty)) {
                                ok = false;
                                break;
                            }
                            IrInst *cp = tmp->def->next;
                            IrInst *st = cp ? cp->next : NULL;
                            IrInst *ds = ap->next;
                            IrInst *da = ds ? ds->next : NULL;
                            if (!cp || cp->op != IR_COPY_VALUE_OP || cp->operand_count != 1 ||
                                !st || st->op != IR_STORE_OP || st->operands[0] != cp->results[0] ||
                                st->operands[1] != tmp ||
                                !ds || ds->op != IR_DESTROY_ADDR_OP || ds->operands[0] != tmp ||
                                !da || da->op != IR_DEALLOC_STACK_OP || da->operands[0] != tmp ||
                                da->next != end_a) {
                                ok = false;
                                break;
                            }
                            if (!str_ty) str_ty = tmp->ty;
                            sg->kind = UTF8_ISEG_STR;
                            sg->val = cp->operands[0];
                            sg->string_use = cp;
                            sg->move_insts[sg->move_count++] = tmp->def;
                            sg->move_insts[sg->move_count++] = cp;
                            sg->move_insts[sg->move_count++] = st;
                            sg->move_insts[sg->move_count++] = ap;
                            sg->move_insts[sg->move_count++] = ds;
                            sg->move_insts[sg->move_count++] = da;
                            sg->move_insts[sg->move_count++] = end_a;
                            n_segs++;
                        }
                    } else {
                        ok = false;
                    }
                } else if (it->op == IR_BEGIN_ACCESS_OP && init_store && !final_ld &&
                           it->at.number == IR_ACCESS_READ && it->result_count == 1) {
                    IrValue *racc = it->results[0];
                    IrInst *ld = it->next;
                    IrInst *ea = ld ? ld->next : NULL;
                    IrInst *fap = ea ? ea->next : NULL;
                    if (fap && fap->op == IR_FUNCTION_REF_OP) fap = fap->next;
                    if (!ld || ld->op != IR_LOAD_OP || ld->operand_count != 1 ||
                        ld->operands[0] != racc || ld->result_count != 1 ||
                        !ea || ea->op != IR_END_ACCESS_OP || ea->operands[0] != racc ||
                        !fap || fap->op != IR_APPLY_OP || fap->operand_count != 3 ||
                        fap->result_count != 1 || fap->operands[1] != ld->results[0] ||
                        !utf8_is_func_sym(fap->operands[0],
                            "$sSS19stringInterpolationSSs013DefaultStringB0V_tcfC")) {
                        ok = false;
                        break;
                    }
                    final_begin = it;
                    final_ld = ld;
                    final_end = ea;
                    final_ap = fap;
                    if (!str_ty) str_ty = fap->results[0]->ty;
                    it = fap;
                } else if (it->op == IR_LOAD_OP && init_store && !final_ld &&
                           (it->at.flags & IR_F_TAKE) && it->result_count == 1) {
                    final_ld = it;
                    IrInst *fap = it->next;
                    if (fap && fap->op == IR_FUNCTION_REF_OP) fap = fap->next;
                    if (!fap || fap->op != IR_APPLY_OP || fap->operand_count != 3 ||
                        fap->result_count != 1 || fap->operands[1] != it->results[0] ||
                        !utf8_is_func_sym(fap->operands[0],
                            "$sSS19stringInterpolationSSs013DefaultStringB0V_tcfC")) {
                        ok = false;
                        break;
                    }
                    final_ap = fap;
                    if (!str_ty) str_ty = fap->results[0]->ty;
                    it = fap;
                } else if (it->op == IR_DESTROY_ADDR_OP && final_ap && !final_dest) {
                    final_dest = it;
                } else if (it->op == IR_DEALLOC_STACK_OP && final_ap && !final_dealloc) {
                    final_dealloc = it;
                } else {
                    ok = false;
                }
            }
            if (!ok || !init_store || !final_ap || !final_dealloc || !n_segs || !str_ty) continue;
            if (!final_dealloc->next) continue;

            /* Verify slot has zero uses outside bb. */
            bool ext_use = false;
            for (uint32_t b2 = 0; b2 < f->blocks.count && !ext_use; b2++) {
                if (f->blocks.items[b2] == bb) continue;
                for (const IrInst *u = f->blocks.items[b2]->first; u && !ext_use; u = u->next) {
                    for (uint32_t k = 0; k < u->operand_count; k++) {
                        if (u->operands[k] == slot) { ext_use = true; break; }
                    }
                }
            }
            if (ext_use) continue;

            /* Verify any lit/init/final function_ref/metatype operands dominate the split. */
            IrFunc *rep_fn = utf8_get_or_make_from_utf8_repairing(m, str_ty);
            const Ty *buf_ty = utf8_make_i64_array_tuple(m->cx, i64_ty, UTF8_INTERP_BUF_CAP / 8u);
            const Ty *scr_ty = utf8_make_i64_array_tuple(m->cx, i64_ty, 3u);
            if (!rep_fn || !buf_ty || !scr_ty) continue;

            /* Move ONLY the interp_slot instructions into slow_bb (keeping all pure user
             * arithmetic in bb so it dominates both fast_bb and slow_bb!).
             * Split at final_ap->next (not final_dealloc->next) so any instruction between
             * final_ap and final_dealloc that consumes orig_res (e.g. storing the String
             * into print's Array<Any> existential buffer) lands in cont_bb, dominated by
             * cont_p. final_dest/final_dealloc are detached from cont_bb into slow_bb below. */
            IrValue *orig_res = final_ap->results[0];
            IrB b = {.m = m, .f = f, .block = bb, .loc = ia->loc, .scope = ia->scope, .implicit = true};
            IrBlock *cont_bb = utf8_split_block(&b, bb, final_ap->next);
            IrBlock *fast_bb = irb_block(&b);
            IrBlock *slow_cleanup_bb = irb_block(&b);
            IrBlock *slow_bb = irb_block(&b);
            IrBlock *fin_bb = irb_block(&b);

            utf8_place_after(f, bb, fast_bb);
            utf8_place_after(f, fast_bb, fin_bb);
            utf8_place_after(f, fin_bb, slow_cleanup_bb);
            utf8_place_after(f, slow_cleanup_bb, slow_bb);
            utf8_place_after(f, slow_bb, cont_bb);

            IrValue *cont_p = irb_param(&b, cont_bb, str_ty, false, IR_OWNED);
            utf8_replace_one(f, arena, orig_res, cont_p);
            for (uint32_t s = 0; s < n_segs; s++)
                if (segs[s].kind == UTF8_ISEG_STR)
                    keep_interp_string(f, &segs[s], final_ap, cont_bb->first);

            /* Helper: collect unique refs used by moved instructions? Actually any function_ref /
             * metatype / integer_literal / string_literal stays in bb and dominates slow_bb! */
            utf8_detach(ia);
            ia->at.flags |= IR_F_IMPLICIT;
            utf8_detach(init_ap);
            utf8_detach(init_store);
            utf8_append(slow_bb, ia);
            utf8_append(slow_bb, init_ap);
            utf8_append(slow_bb, init_store);
            for (uint32_t s = 0; s < n_segs; s++) {
                for (uint32_t k = 0; k < segs[s].move_count; k++) {
                    IrInst *mi = segs[s].move_insts[k];
                    if (mi->block) {
                        /* Maintain order: for lit, ls->def must precede ap. */
                        utf8_detach(mi);
                        utf8_append(slow_bb, mi);
                    }
                }
            }
            /* Note: for lit segment, move_insts[0] was begin_access and [1] was ls->def,
             * which is valid because ls->def does not depend on begin_access! */
            if (final_begin) { utf8_detach(final_begin); utf8_append(slow_bb, final_begin); }
            utf8_detach(final_ld);
            utf8_append(slow_bb, final_ld);
            if (final_end) { utf8_detach(final_end); utf8_append(slow_bb, final_end); }
            utf8_detach(final_ap);
            utf8_append(slow_bb, final_ap);
            if (final_dest) { utf8_detach(final_dest); utf8_append(slow_bb, final_dest); }
            utf8_detach(final_dealloc);
            utf8_append(slow_bb, final_dealloc);
            irb_at(&b, slow_bb);
            irb_br(&b, cont_bb, &orig_res, 1);

            /* bb -> fast_bb */
            irb_at(&b, bb);
            irb_br(&b, fast_bb, NULL, 0);

            /* fast_bb: allocate buf[256], scr[24], pos_slot = 0. */
            irb_at(&b, fast_bb);
            IrValue *buf_stk = irb_inst(&b, IR_ALLOC_STACK_OP, NULL, 0,
                                        &(IrAttrs){.ty = buf_ty}, NULL, 0)->results[0];
            IrValue *buf_rp = irb_inst(&b, IR_ADDRESS_TO_POINTER_OP, &buf_stk, 1,
                                       NULL, NULL, 0)->results[0];
            IrValue *scr_stk = irb_inst(&b, IR_ALLOC_STACK_OP, NULL, 0,
                                        &(IrAttrs){.ty = scr_ty}, NULL, 0)->results[0];
            IrValue *scr_rp = irb_inst(&b, IR_ADDRESS_TO_POINTER_OP, &scr_stk, 1,
                                       NULL, NULL, 0)->results[0];
            IrValue *pos_slot = irb_inst(&b, IR_ALLOC_STACK_OP, NULL, 0,
                                         &(IrAttrs){.ty = i64_ty}, NULL, 0)->results[0];
            IrValue *zero = irb_int(&b, i64_ty, 0);
            IrValue *one = irb_int(&b, i64_ty, 1);
            IrValue *c256 = irb_int(&b, i64_ty, UTF8_INTERP_BUF_CAP);
            irb_store(&b, zero, pos_slot, IR_F_TRIVIAL);

            /* slow_cleanup_bb: dealloc stack buffers and fall back to slow_bb. */
            irb_at(&b, slow_cleanup_bb);
            (void)irb_inst(&b, IR_DEALLOC_STACK_OP, &pos_slot, 1, NULL, NULL, 0);
            (void)irb_inst(&b, IR_DEALLOC_STACK_OP, &scr_stk, 1, NULL, NULL, 0);
            (void)irb_inst(&b, IR_DEALLOC_STACK_OP, &buf_stk, 1, NULL, NULL, 0);
            irb_br(&b, slow_bb, NULL, 0);

            /* Emit each segment inline into b.block. */
            irb_at(&b, fast_bb);
            for (uint32_t s = 0; s < n_segs; s++) {
                Utf8InterpSeg *sg = &segs[s];
                if (sg->kind == UTF8_ISEG_LIT) {
                    uint32_t llen = sg->lit.len;
                    if (llen == 0) continue;
                    IrValue *cur_p = irb_load(&b, pos_slot, IR_F_TRIVIAL);
                    IrValue *lv = irb_int(&b, i64_ty, (int64_t)llen);
                    IrValue *np = irb_inst(&b, IR_BUILTIN_OP, (IrValue *const[]){cur_p, lv}, 2,
                                           &(IrAttrs){.text = sv_from_cstr("add_Int64")}, &i64_ty, 1)->results[0];
                    IrValue *ovf = irb_inst(&b, IR_BUILTIN_OP, (IrValue *const[]){np, c256}, 2,
                                            &(IrAttrs){.text = sv_from_cstr("cmp_ugt_Int64")}, &i1_ty, 1)->results[0];
                    IrBlock *ok_bb = irb_block(&b);
                    utf8_place_after(f, b.block, ok_bb);
                    irb_cond_br(&b, ovf, slow_cleanup_bb, ok_bb);
                    irb_at(&b, ok_bb);
                    for (uint32_t k = 0; k < llen; k++) {
                        IrValue *kv = irb_int(&b, i64_ty, (int64_t)k);
                        IrValue *dp = irb_inst(&b, IR_BUILTIN_OP, (IrValue *const[]){cur_p, kv}, 2,
                                               &(IrAttrs){.text = sv_from_cstr("add_Int64")}, &i64_ty, 1)->results[0];
                        IrValue *bv = irb_int(&b, i8_ty, (int64_t)(uint8_t)sg->lit.ptr[k]);
                        utf8_emit_buf_store_byte(&b, buf_rp, dp, i8_ty, bv);
                    }
                    irb_store(&b, np, pos_slot, IR_F_TRIVIAL);
                } else if (sg->kind == UTF8_ISEG_INT) {
                    IrValue *cur_p = irb_load(&b, pos_slot, IR_F_TRIVIAL);
                    IrValue *c20 = irb_int(&b, i64_ty, 20);
                    IrValue *need = irb_inst(&b, IR_BUILTIN_OP, (IrValue *const[]){cur_p, c20}, 2,
                                             &(IrAttrs){.text = sv_from_cstr("add_Int64")}, &i64_ty, 1)->results[0];
                    IrValue *ovf = irb_inst(&b, IR_BUILTIN_OP, (IrValue *const[]){need, c256}, 2,
                                            &(IrAttrs){.text = sv_from_cstr("cmp_ugt_Int64")}, &i1_ty, 1)->results[0];
                    IrBlock *ok_bb = irb_block(&b);
                    utf8_place_after(f, b.block, ok_bb);
                    irb_cond_br(&b, ovf, slow_cleanup_bb, ok_bb);

                    IrBlock *neg_bb = irb_block(&b);
                    IrBlock *pos_bb = irb_block(&b);
                    IrBlock *d_hdr = irb_block(&b);
                    IrBlock *d_done = irb_block(&b);
                    utf8_place_after(f, ok_bb, neg_bb);
                    utf8_place_after(f, neg_bb, pos_bb);
                    utf8_place_after(f, pos_bb, d_hdr);
                    utf8_place_after(f, d_hdr, d_done);

                    irb_at(&b, ok_bb);
                    IrValue *raw_i = irb_inst(&b, IR_STRUCT_EXTRACT_OP, &sg->val, 1,
                                              &(IrAttrs){.decl = int_val_fld}, NULL, 0)->results[0];
                    IrValue *is_neg = irb_inst(&b, IR_BUILTIN_OP, (IrValue *const[]){raw_i, zero}, 2,
                                               &(IrAttrs){.text = sv_from_cstr("cmp_slt_Int64")}, &i1_ty, 1)->results[0];
                    IrValue *c24 = irb_int(&b, i64_ty, 24);
                    irb_cond_br(&b, is_neg, neg_bb, pos_bb);

                    irb_at(&b, neg_bb);
                    IrValue *minus = irb_int(&b, i8_ty, '-');
                    utf8_emit_buf_store_byte(&b, buf_rp, cur_p, i8_ty, minus);
                    IrValue *p1 = irb_inst(&b, IR_BUILTIN_OP, (IrValue *const[]){cur_p, one}, 2,
                                           &(IrAttrs){.text = sv_from_cstr("add_Int64")}, &i64_ty, 1)->results[0];
                    irb_store(&b, p1, pos_slot, IR_F_TRIVIAL);
                    IrValue *neg_u = irb_inst(&b, IR_BUILTIN_OP, (IrValue *const[]){zero, raw_i}, 2,
                                              &(IrAttrs){.text = sv_from_cstr("sub_Int64")}, &i64_ty, 1)->results[0];
                    irb_br(&b, d_hdr, (IrValue *const[]){neg_u, c24}, 2);

                    irb_at(&b, pos_bb);
                    irb_br(&b, d_hdr, (IrValue *const[]){raw_i, c24}, 2);

                    /* Backward digit loop into scr_rp[0..23], guaranteed >= 1 digit. */
                    IrValue *du = irb_param(&b, d_hdr, i64_ty, false, IR_NONE);
                    IrValue *dk = irb_param(&b, d_hdr, i64_ty, false, IR_NONE);
                    irb_at(&b, d_hdr);
                    IrValue *c10 = irb_int(&b, i64_ty, 10);
                    IrValue *c48 = irb_int(&b, i64_ty, '0');
                    IrValue *q = irb_inst(&b, IR_BUILTIN_OP, (IrValue *const[]){du, c10}, 2,
                                          &(IrAttrs){.text = sv_from_cstr("udiv_Int64")}, &i64_ty, 1)->results[0];
                    IrValue *rem = irb_inst(&b, IR_BUILTIN_OP, (IrValue *const[]){du, c10}, 2,
                                            &(IrAttrs){.text = sv_from_cstr("urem_Int64")}, &i64_ty, 1)->results[0];
                    IrValue *ch64 = irb_inst(&b, IR_BUILTIN_OP, (IrValue *const[]){rem, c48}, 2,
                                             &(IrAttrs){.text = sv_from_cstr("add_Int64")}, &i64_ty, 1)->results[0];
                    IrValue *ch8 = irb_inst(&b, IR_BUILTIN_OP, &ch64, 1,
                                            &(IrAttrs){.text = sv_from_cstr("trunc_Int64_Int8")}, &i8_ty, 1)->results[0];
                    IrValue *nk = irb_inst(&b, IR_BUILTIN_OP, (IrValue *const[]){dk, one}, 2,
                                           &(IrAttrs){.text = sv_from_cstr("sub_Int64")}, &i64_ty, 1)->results[0];
                    utf8_emit_buf_store_byte(&b, scr_rp, nk, i8_ty, ch8);
                    IrValue *more = irb_inst(&b, IR_BUILTIN_OP, (IrValue *const[]){q, zero}, 2,
                                             &(IrAttrs){.text = sv_from_cstr("cmp_ne_Int64")}, &i1_ty, 1)->results[0];
                    IrValue *c_args[2] = {q, nk};
                    IrValue *e_args[1] = {nk};
                    IrSucc *succs = ONE_NEW_N(arena, IrSucc, 2);
                    succs[0] = (IrSucc){.block = d_hdr, .first = 1, .count = 2};
                    succs[1] = (IrSucc){.block = d_done, .first = 3, .count = 1};
                    IrValue *ops[4] = {more, c_args[0], c_args[1], e_args[0]};
                    (void)irb_inst(&b, IR_COND_BR_OP, ops, 4,
                                   &(IrAttrs){.succs = succs, .succ_count = 2}, NULL, 0);

                    IrValue *start_k = irb_param(&b, d_done, i64_ty, false, IR_NONE);
                    irb_at(&b, d_done);
                    IrValue *dlen = irb_inst(&b, IR_BUILTIN_OP, (IrValue *const[]){c24, start_k}, 2,
                                             &(IrAttrs){.text = sv_from_cstr("sub_Int64")}, &i64_ty, 1)->results[0];
                    IrValue *dsrc = irb_inst(&b, IR_INDEX_RAW_POINTER_OP, (IrValue *const[]){scr_rp, start_k}, 2,
                                             NULL, NULL, 0)->results[0];
                    utf8_emit_interp_copy_loop(&b, buf_rp, pos_slot, dsrc, dlen, d_done, i64_ty, i8_ty, i1_ty);
                } else if (sg->kind == UTF8_ISEG_STR) {
                    /* Read (w0, w1) of String without calling generic witness. */
                    IrValue *stmp = irb_inst(&b, IR_ALLOC_STACK_OP, NULL, 0,
                                             &(IrAttrs){.ty = str_ty}, NULL, 0)->results[0];
                    IrValue *scp = irb_inst(&b, IR_COPY_VALUE_OP, &sg->val, 1, NULL, NULL, 0)->results[0];
                    irb_store(&b, scp, stmp, IR_F_INIT);
                    IrValue *srp = irb_inst(&b, IR_ADDRESS_TO_POINTER_OP, &stmp, 1, NULL, NULL, 0)->results[0];
                    IrValue *p0 = irb_inst(&b, IR_POINTER_TO_ADDRESS_OP, &srp, 1,
                                           &(IrAttrs){.ty = i64_ty}, NULL, 0)->results[0];
                    IrValue *w0 = irb_load(&b, p0, IR_F_TRIVIAL);
                    IrValue *c8 = irb_int(&b, i64_ty, 8);
                    IrValue *rp1 = irb_inst(&b, IR_INDEX_RAW_POINTER_OP, (IrValue *const[]){srp, c8}, 2,
                                            NULL, NULL, 0)->results[0];
                    IrValue *p1 = irb_inst(&b, IR_POINTER_TO_ADDRESS_OP, &rp1, 1,
                                           &(IrAttrs){.ty = i64_ty}, NULL, 0)->results[0];
                    IrValue *w1 = irb_load(&b, p1, IR_F_TRIVIAL);

                    IrValue *sm_m = irb_int(&b, i64_ty, (int64_t)UINT64_C(0x2000000000000000));
                    IrValue *sm_b = irb_inst(&b, IR_BUILTIN_OP, (IrValue *const[]){w1, sm_m}, 2,
                                             &(IrAttrs){.text = sv_from_cstr("and_Int64")}, &i64_ty, 1)->results[0];
                    IrValue *is_sm = irb_inst(&b, IR_BUILTIN_OP, (IrValue *const[]){sm_b, zero}, 2,
                                              &(IrAttrs){.text = sv_from_cstr("cmp_ne_Int64")}, &i1_ty, 1)->results[0];
                    IrBlock *sm_bb = irb_block(&b);
                    IrBlock *lg_chk = irb_block(&b);
                    IrBlock *lg_bb = irb_block(&b);
                    IrBlock *s_fail = irb_block(&b);
                    IrBlock *s_copy = irb_block(&b);
                    IrBlock *s_after = irb_block(&b);
                    utf8_place_after(f, b.block, sm_bb);
                    utf8_place_after(f, sm_bb, lg_chk);
                    utf8_place_after(f, lg_chk, lg_bb);
                    utf8_place_after(f, lg_bb, s_fail);
                    utf8_place_after(f, s_fail, s_copy);
                    utf8_place_after(f, s_copy, s_after);
                    irb_cond_br(&b, is_sm, sm_bb, lg_chk);

                    irb_at(&b, sm_bb);
                    IrValue *c56 = irb_int(&b, i64_ty, 56);
                    IrValue *c15 = irb_int(&b, i64_ty, 15);
                    IrValue *sl_sh = irb_inst(&b, IR_BUILTIN_OP, (IrValue *const[]){w1, c56}, 2,
                                              &(IrAttrs){.text = sv_from_cstr("lshr_Int64")}, &i64_ty, 1)->results[0];
                    IrValue *sl_sm = irb_inst(&b, IR_BUILTIN_OP, (IrValue *const[]){sl_sh, c15}, 2,
                                              &(IrAttrs){.text = sv_from_cstr("and_Int64")}, &i64_ty, 1)->results[0];
                    irb_br(&b, s_copy, (IrValue *const[]){srp, sl_sm}, 2);

                    irb_at(&b, lg_chk);
                    IrValue *fl_m = irb_int(&b, i64_ty, (int64_t)UINT64_C(0x7000000000000000));
                    IrValue *fl_b = irb_inst(&b, IR_BUILTIN_OP, (IrValue *const[]){w1, fl_m}, 2,
                                             &(IrAttrs){.text = sv_from_cstr("and_Int64")}, &i64_ty, 1)->results[0];
                    IrValue *fl_ok = irb_inst(&b, IR_BUILTIN_OP, (IrValue *const[]){fl_b, zero}, 2,
                                              &(IrAttrs){.text = sv_from_cstr("cmp_eq_Int64")}, &i1_ty, 1)->results[0];
                    IrValue *cg_m = irb_int(&b, i64_ty, (int64_t)UINT64_C(0x1000000000000000));
                    IrValue *cg_b = irb_inst(&b, IR_BUILTIN_OP, (IrValue *const[]){w0, cg_m}, 2,
                                             &(IrAttrs){.text = sv_from_cstr("and_Int64")}, &i64_ty, 1)->results[0];
                    IrValue *cg_ok = irb_inst(&b, IR_BUILTIN_OP, (IrValue *const[]){cg_b, zero}, 2,
                                              &(IrAttrs){.text = sv_from_cstr("cmp_ne_Int64")}, &i1_ty, 1)->results[0];
                    IrValue *nat_ok = irb_inst(&b, IR_BUILTIN_OP, (IrValue *const[]){fl_ok, cg_ok}, 2,
                                               &(IrAttrs){.text = sv_from_cstr("and_Int1")}, &i1_ty, 1)->results[0];
                    irb_cond_br(&b, nat_ok, lg_bb, s_fail);

                    irb_at(&b, lg_bb);
                    IrValue *len_m = irb_int(&b, i64_ty, (int64_t)UINT64_C(0x0000FFFFFFFFFFFF));
                    IrValue *sl_lg = irb_inst(&b, IR_BUILTIN_OP, (IrValue *const[]){w0, len_m}, 2,
                                              &(IrAttrs){.text = sv_from_cstr("and_Int64")}, &i64_ty, 1)->results[0];
                    IrValue *pt_m = irb_int(&b, i64_ty, (int64_t)UINT64_C(0x00FFFFFFFFFFFFFF));
                    IrValue *pt_i = irb_inst(&b, IR_BUILTIN_OP, (IrValue *const[]){w1, pt_m}, 2,
                                             &(IrAttrs){.text = sv_from_cstr("and_Int64")}, &i64_ty, 1)->results[0];
                    IrValue *pt_p = irb_inst(&b, IR_BUILTIN_OP, &pt_i, 1,
                                             &(IrAttrs){.text = sv_from_cstr("inttoptr_RawPointer")},
                                             &rp_ty, 1)->results[0];
                    IrValue *c32 = irb_int(&b, i64_ty, 32);
                    IrValue *lg_src = irb_inst(&b, IR_INDEX_RAW_POINTER_OP, (IrValue *const[]){pt_p, c32}, 2,
                                               NULL, NULL, 0)->results[0];
                    irb_br(&b, s_copy, (IrValue *const[]){lg_src, sl_lg}, 2);

                    irb_at(&b, s_fail);
                    irb_inst(&b, IR_DESTROY_ADDR_OP, &stmp, 1, NULL, NULL, 0);
                    (void)irb_inst(&b, IR_DEALLOC_STACK_OP, &stmp, 1, NULL, NULL, 0);
                    irb_br(&b, slow_cleanup_bb, NULL, 0);

                    IrValue *sp_src = irb_param(&b, s_copy, rp_ty, false, IR_NONE);
                    IrValue *sp_len = irb_param(&b, s_copy, i64_ty, false, IR_NONE);
                    irb_at(&b, s_copy);
                    IrValue *cur_p = irb_load(&b, pos_slot, IR_F_TRIVIAL);
                    IrValue *np = irb_inst(&b, IR_BUILTIN_OP, (IrValue *const[]){cur_p, sp_len}, 2,
                                           &(IrAttrs){.text = sv_from_cstr("add_Int64")}, &i64_ty, 1)->results[0];
                    IrValue *ovf = irb_inst(&b, IR_BUILTIN_OP, (IrValue *const[]){np, c256}, 2,
                                            &(IrAttrs){.text = sv_from_cstr("cmp_ugt_Int64")}, &i1_ty, 1)->results[0];
                    irb_cond_br(&b, ovf, s_fail, s_after);

                    irb_at(&b, s_after);
                    utf8_emit_interp_copy_loop(&b, buf_rp, pos_slot, sp_src, sp_len, s_after, i64_ty, i8_ty, i1_ty);
                    irb_inst(&b, IR_DESTROY_ADDR_OP, &stmp, 1, NULL, NULL, 0);
                    (void)irb_inst(&b, IR_DEALLOC_STACK_OP, &stmp, 1, NULL, NULL, 0);
                }
            }

            /* Finalize: branch to fin_bb, create String from buf_rp[0..final_len]. */
            irb_br(&b, fin_bb, NULL, 0);
            irb_at(&b, fin_bb);
            IrValue *final_len = irb_load(&b, pos_slot, IR_F_TRIVIAL);
            IrValue *rfn = irb_inst(&b, IR_FUNCTION_REF_OP, NULL, 0,
                                    &(IrAttrs){.func = rep_fn}, NULL, 0)->results[0];
            IrInst *rap = irb_inst(&b, IR_APPLY_OP, (IrValue *const[]){rfn, buf_rp, final_len}, 3,
                                   NULL, NULL, 0);
            IrValue *fast_res = rap->results[0];
            (void)irb_inst(&b, IR_DEALLOC_STACK_OP, &pos_slot, 1, NULL, NULL, 0);
            (void)irb_inst(&b, IR_DEALLOC_STACK_OP, &scr_stk, 1, NULL, NULL, 0);
            (void)irb_inst(&b, IR_DEALLOC_STACK_OP, &buf_stk, 1, NULL, NULL, 0);
            irb_br(&b, cont_bb, &fast_res, 1);

            changed = true;
            break;
        }
        if (changed) break; /* restart after CFG split */
    }
    if (changed) ir_preds(f);
    return changed;
}

/* ---- General Dictionary<String, Int>.subscript(_:default:).modify fast-path ---- */

static const char *const k_utf8_sym_dict_default_mod = "$sSD_7defaultq_x_q_yXKtciM";
static const char *const k_utf8_sym_hasher_seed = "$ss6HasherV5_seedABSi_tcfC";
static const char *const k_utf8_sym_str_hash_into = "$sSS4hash4intoys6HasherVz_tF";
static const char *const k_utf8_sym_hasher_fin = "$ss6HasherV9_finalizeSiyF";
static const char *const k_utf8_sym_hasher_u64 = "$ss6HasherV5_hash4seed5bytes5countS2i_s6UInt64VSitFZ";
static const char *const k_utf8_sym_hasher_bytes = "$ss6HasherV5_hash4seed5bytesS2i_SWtFZ";
static const char *const k_utf8_sym_uniq_native = "swift_isUniquelyReferenced_nonNull_native";

static bool utf8_is_swift_dict_ty(const Ty *ty) {
    if (!ty || !ty_is(ty, TY_NOMINAL)) return false;
    const Dcl *d = ty_decl(ty);
    return d && d->kind == DCL_STRUCT && d->parent &&
           sv_same_cstr(d->parent->name, "Swift") &&
           sv_same_cstr(d->name, "Dictionary");
}

static IrFunc *utf8_get_or_make_uniq_native(IrModule *m) {
    IrFunc *fn = ir_find_func(m, k_utf8_sym_uniq_native);
    if (fn && fn->sig && fn->sig->param_count == 1 && fn->sig->result_count == 1) return fn;
    const Ty *rp_ty = ty_builtin(m->cx, "RawPointer");
    const Ty *i1_ty = ty_builtin(m->cx, "Int1");
    if (!rp_ty || !i1_ty) return NULL;
    IrSlotTy p = {.ty = rp_ty, .conv = IR_IN_TRIVIAL};
    IrSlotTy r = {.ty = i1_ty, .conv = IR_OUT_TRIVIAL};
    IrSig s = {.rep = IR_REP_THIN, .params = &p, .param_count = 1, .results = &r, .result_count = 1};
    const IrSig *sig = ir_sig(m->cx, &s);
    return sig ? ir_func(m, k_utf8_sym_uniq_native, IR_EXTERNAL, sig, NULL) : NULL;
}

static IrFunc *utf8_get_or_make_hasher_seed(IrModule *m, const Ty *hasher_ty) {
    IrFunc *fn = ir_find_func(m, k_utf8_sym_hasher_seed);
    if (fn && fn->sig && fn->sig->param_count == 1 && fn->sig->result_count == 1) return fn;
    const Ty *i64_ty = ty_builtin(m->cx, "Int64");
    if (!i64_ty || !hasher_ty) return NULL;
    IrSlotTy p = {.ty = i64_ty, .conv = IR_IN_TRIVIAL};
    IrSlotTy r = {.ty = hasher_ty, .conv = IR_INDIRECT_OUT};
    IrSig s = {.rep = IR_REP_THIN, .params = &p, .param_count = 1, .results = &r, .result_count = 1};
    const IrSig *sig = ir_sig(m->cx, &s);
    return sig ? ir_func(m, k_utf8_sym_hasher_seed, IR_EXTERNAL, sig, NULL) : NULL;
}

static IrFunc *utf8_get_or_make_str_hash_into(IrModule *m, const Ty *hasher_ty, const Ty *str_ty) {
    IrFunc *fn = ir_find_func(m, k_utf8_sym_str_hash_into);
    if (fn && fn->sig && fn->sig->param_count == 2 && fn->sig->result_count == 0) return fn;
    if (!hasher_ty || !str_ty) return NULL;
    IrSlotTy params[2] = {
        {.ty = hasher_ty, .conv = IR_INDIRECT_INOUT},
        {.ty = str_ty, .conv = IR_IN_GUARANTEED},
    };
    IrSig s = {.rep = IR_REP_THIN, .params = params, .param_count = 2};
    const IrSig *sig = ir_sig(m->cx, &s);
    return sig ? ir_func(m, k_utf8_sym_str_hash_into, IR_EXTERNAL, sig, NULL) : NULL;
}

static IrFunc *utf8_get_or_make_hasher_fin(IrModule *m, const Ty *hasher_ty) {
    IrFunc *fn = ir_find_func(m, k_utf8_sym_hasher_fin);
    if (fn && fn->sig && fn->sig->param_count == 1 && fn->sig->result_count == 1) return fn;
    const Ty *i64_ty = ty_builtin(m->cx, "Int64");
    if (!i64_ty || !hasher_ty) return NULL;
    IrSlotTy p = {.ty = hasher_ty, .conv = IR_INDIRECT_INOUT};
    IrSlotTy r = {.ty = i64_ty, .conv = IR_OUT_TRIVIAL};
    IrSig s = {.rep = IR_REP_METHOD, .params = &p, .param_count = 1, .results = &r, .result_count = 1};
    const IrSig *sig = ir_sig(m->cx, &s);
    return sig ? ir_func(m, k_utf8_sym_hasher_fin, IR_EXTERNAL, sig, NULL) : NULL;
}

static IrFunc *utf8_get_or_make_hasher_u64(IrModule *m) {
    IrFunc *fn = ir_find_func(m, k_utf8_sym_hasher_u64);
    if (fn && fn->sig && fn->sig->param_count == 3 && fn->sig->result_count == 1) return fn;
    const Ty *i64_ty = ty_builtin(m->cx, "Int64");
    if (!i64_ty) return NULL;
    IrSlotTy params[3] = {
        {.ty = i64_ty, .conv = IR_IN_TRIVIAL},
        {.ty = i64_ty, .conv = IR_IN_TRIVIAL},
        {.ty = i64_ty, .conv = IR_IN_TRIVIAL},
    };
    IrSlotTy r = {.ty = i64_ty, .conv = IR_OUT_TRIVIAL};
    IrSig s = {.rep = IR_REP_THIN, .params = params, .param_count = 3, .results = &r, .result_count = 1};
    const IrSig *sig = ir_sig(m->cx, &s);
    return sig ? ir_func(m, k_utf8_sym_hasher_u64, IR_EXTERNAL, sig, NULL) : NULL;
}

static IrFunc *utf8_get_or_make_hasher_bytes(IrModule *m) {
    IrFunc *fn = ir_find_func(m, k_utf8_sym_hasher_bytes);
    if (fn && fn->sig && fn->sig->param_count == 3 && fn->sig->result_count == 1) return fn;
    const Ty *i64_ty = ty_builtin(m->cx, "Int64");
    const Ty *rp_ty = ty_builtin(m->cx, "RawPointer");
    if (!i64_ty || !rp_ty) return NULL;
    IrSlotTy params[3] = {
        {.ty = i64_ty, .conv = IR_IN_TRIVIAL},
        {.ty = rp_ty, .conv = IR_IN_TRIVIAL},
        {.ty = rp_ty, .conv = IR_IN_TRIVIAL},
    };
    IrSlotTy r = {.ty = i64_ty, .conv = IR_OUT_TRIVIAL};
    IrSig s = {.rep = IR_REP_THIN, .params = params, .param_count = 3, .results = &r, .result_count = 1};
    const IrSig *sig = ir_sig(m->cx, &s);
    return sig ? ir_func(m, k_utf8_sym_hasher_bytes, IR_EXTERNAL, sig, NULL) : NULL;
}

static bool utf8_is_pure_coro_rmw_inst(const IrInst *it) {
    switch (it->op) {
    case IR_LOAD_OP: return (it->at.flags & IR_F_TRIVIAL) != 0;
    case IR_STORE_OP: return (it->at.flags & IR_F_TRIVIAL) != 0;
    case IR_STRUCT_OP:
    case IR_STRUCT_EXTRACT_OP:
    case IR_INTEGER_LITERAL_OP:
    case IR_BUILTIN_OP:
        return true;
    default:
        return false;
    }
}

static bool lower_dict_string_default_modify(IrModule *m, IrFunc *f, Arena *arena) {
    if (!m->cx || !m->cx->options || m->cx->options->optimize != ONE_LEVEL_SPEED) return false;
    if (f->blocks.count + 24u > 512u) return false;
    const Ty *i64_ty = ty_builtin(m->cx, "Int64");
    const Ty *i8_ty = ty_builtin(m->cx, "Int8");
    const Ty *i1_ty = ty_builtin(m->cx, "Int1");
    const Ty *rp_ty = ty_builtin(m->cx, "RawPointer");
    if (!i64_ty || !i8_ty || !i1_ty || !rp_ty) return false;
    const Dcl *hasher_d = dcl_find_type(m->cx, "Swift", "Hasher");
    const Ty *hasher_ty = hasher_d ? ty_nominal(m->cx, hasher_d, NULL, 0) : NULL;
    if (!hasher_ty) return false;

    bool changed = false;
    uint32_t skip_cap = f->block_count + 128u;
    bool *skip_bb = ONE_NEW_N(arena, bool, skip_cap);
    uint32_t rewrites = 0;

    for (uint32_t bi = 0; bi < f->blocks.count && rewrites < 8u; bi++) {
        IrBlock *bb = f->blocks.items[bi];
        if (!bb || (bb->id < skip_cap && skip_bb[bb->id])) continue;
        if (f->blocks.count + 24u > 512u) break;

        for (IrInst *ba = bb->first; ba && rewrites < 8u; ba = ba->next) {
            if ((ba->at.flags & IR_F_IMPLICIT) || ba->op != IR_BEGIN_APPLY_OP || ba->operand_count != 4 || ba->result_count != 2)
                continue;
            if (!utf8_is_func_sym(ba->operands[0], k_utf8_sym_dict_default_mod)) continue;
            IrValue *key_ad = ba->operands[1];
            IrValue *dict_ad = ba->operands[3];
            IrValue *val_ad = ba->results[0];
            IrValue *tok = ba->results[1];
            if (!key_ad || !key_ad->is_addr || !utf8_is_swift_string_ty(key_ad->ty)) continue;
            if (!dict_ad || !dict_ad->is_addr || !utf8_is_swift_dict_ty(dict_ad->ty)) continue;
            if (!val_ad || !val_ad->is_addr || !is_swift_int_ty(val_ad->ty)) continue;

            /* Find matching end_apply %tok in the same block with pure trivial RMW body. */
            IrInst *ea = NULL;
            uint32_t body_n = 0;
            bool body_ok = true;
            for (IrInst *it = ba->next; it; it = it->next) {
                if (it->op == IR_END_APPLY_OP && it->operand_count == 1 && it->operands[0] == tok) {
                    ea = it;
                    break;
                }
                if (++body_n > 16u || !utf8_is_pure_coro_rmw_inst(it) ||
                    it->operand_count > 8u || it->result_count > 2u) {
                    body_ok = false;
                    break;
                }
            }
            if (!body_ok || !ea || !ea->next || body_n == 0) continue;
            /* Verify no value defined inside body is used outside body, and tok only used by ea. */
            if (tok->uses != 1u) continue;
            bool leak_out = false;
            for (IrInst *it = ba->next; it != ea && !leak_out; it = it->next) {
                for (uint32_t r = 0; r < it->result_count && !leak_out; r++) {
                    IrValue *rv = it->results[r];
                    for (uint32_t b2 = 0; b2 < f->blocks.count && !leak_out; b2++) {
                        for (const IrInst *u = f->blocks.items[b2]->first; u && !leak_out; u = u->next) {
                            if (u->block == bb) {
                                /* Check if u is outside ba..ea */
                                bool in_body = false;
                                for (const IrInst *t = ba->next; t != ea; t = t->next) {
                                    if (t == u) { in_body = true; break; }
                                }
                                if (in_body) continue;
                            }
                            for (uint32_t k = 0; k < u->operand_count; k++) {
                                if (u->operands[k] == rv) { leak_out = true; break; }
                            }
                        }
                    }
                }
            }
            if (leak_out) continue;

            const Ty *str_ty = key_ad->ty;
            const Ty *val_ty = val_ad->ty;
            IrFunc *uniq_fn = utf8_get_or_make_uniq_native(m);
            IrFunc *seed_fn = utf8_get_or_make_hasher_seed(m, hasher_ty);
            IrFunc *hash_fn = utf8_get_or_make_str_hash_into(m, hasher_ty, str_ty);
            IrFunc *fin_fn = utf8_get_or_make_hasher_fin(m, hasher_ty);
            IrFunc *h_u64_fn = utf8_get_or_make_hasher_u64(m);
            IrFunc *h_bytes_fn = utf8_get_or_make_hasher_bytes(m);
            if (!uniq_fn || !seed_fn || !hash_fn || !fin_fn || !h_u64_fn || !h_bytes_fn) continue;

            /* If key_ad is a local stack temp initialized by `store [init] (load [copy] %src)`
             * and destroyed right after `end_apply`, sink the copy + destroy into slow_bb
             * so the fast path borrows %src directly with zero retain/release. */
            IrInst *key_st = NULL, *key_load = NULL, *key_da = NULL;
            IrValue *src_elem = NULL;
            if (key_ad->def && key_ad->def->op == IR_ALLOC_STACK_OP &&
                ea->next && ea->next->op == IR_DESTROY_ADDR_OP &&
                ea->next->operand_count == 1 && ea->next->operands[0] == key_ad &&
                ea->next->next) {
                IrInst *cand_st = NULL;
                for (IrInst *it = ba->prev; it; it = it->prev) {
                    if (it->op == IR_STORE_OP && it->operand_count == 2 &&
                        it->operands[1] == key_ad && (it->at.flags & IR_F_INIT)) {
                        cand_st = it;
                        break;
                    }
                    if (it->op == IR_STORE_OP || it->op == IR_COPY_ADDR_OP ||
                        it->op == IR_DESTROY_ADDR_OP ||
                        (ir_may_call(it) && it->op != IR_PARTIAL_APPLY_OP))
                        break;
                }
                if (cand_st && cand_st->operands[0] && cand_st->operands[0]->uses == 1u &&
                    cand_st->operands[0]->def && cand_st->operands[0]->def->block == bb &&
                    cand_st->operands[0]->def->op == IR_LOAD_OP &&
                    (cand_st->operands[0]->def->at.flags & IR_F_COPY) &&
                    !(cand_st->operands[0]->def->at.flags & IR_F_TAKE) &&
                    cand_st->operands[0]->def->operand_count == 1 &&
                    cand_st->operands[0]->def->operands[0] &&
                    cand_st->operands[0]->def->operands[0]->is_addr &&
                    cand_st->operands[0]->def->operands[0]->ty == str_ty &&
                    cand_st->operands[0]->def->operands[0]->def &&
                    cand_st->operands[0]->def->operands[0]->def->op != IR_GLOBAL_ADDR_OP) {
                    IrValue *cand_src = cand_st->operands[0]->def->operands[0];
                    bool src_ok = true;
                    for (IrInst *it = cand_st->operands[0]->def->next; it && it != ba; it = it->next) {
                        if (it->op == IR_STORE_OP && it->operand_count >= 2 &&
                            it->operands[1] == cand_src) { src_ok = false; break; }
                        if (it->op == IR_COPY_ADDR_OP && it->operand_count >= 2 &&
                            it->operands[1] == cand_src) { src_ok = false; break; }
                        if (it->op == IR_DESTROY_ADDR_OP && it->operand_count >= 1 &&
                            it->operands[0] == cand_src) { src_ok = false; break; }
                        if (it->op == IR_DEALLOC_STACK_OP && it->operand_count >= 1 &&
                            it->operands[0] == cand_src) { src_ok = false; break; }
                        if (it->op == IR_APPLY_OP || it->op == IR_TRY_APPLY_OP ||
                            it->op == IR_BEGIN_APPLY_OP) { src_ok = false; break; }
                    }
                    uint32_t k_exp = 3u;
                    bool k_clean = src_ok;
                    for (uint32_t b2 = 0; b2 < f->blocks.count && k_clean; b2++) {
                        for (const IrInst *u = f->blocks.items[b2]->first; u && k_clean; u = u->next) {
                            for (uint32_t k = 0; k < u->operand_count; k++) {
                                if (u->operands[k] != key_ad) continue;
                                if (u == cand_st || u == ba || u == ea->next) continue;
                                if (u->op == IR_DEALLOC_STACK_OP && u->operand_count == 1) {
                                    k_exp++;
                                    continue;
                                }
                                k_clean = false;
                                break;
                            }
                        }
                    }
                    if (k_clean && key_ad->uses == k_exp) {
                        key_st = cand_st;
                        key_load = cand_st->operands[0]->def;
                        key_da = ea->next;
                        src_elem = cand_src;
                    }
                }
            }
            IrValue *borrow_key_ad = src_elem ? src_elem : key_ad;

            /* Record body instructions to clone onto hit_bb. */
            IrInst *body_insts[16];
            uint32_t bi_n = 0;
            for (IrInst *it = ba->next; it != ea; it = it->next) body_insts[bi_n++] = it;

            IrB b = {.m = m, .f = f, .block = bb, .loc = ba->loc, .scope = ba->scope, .implicit = true};
            IrBlock *cont_bb = utf8_split_block(&b, bb, key_da ? key_da->next : ea->next);
            IrBlock *slow_bb = utf8_split_block(&b, bb, ba);
            IrBlock *uniq_bb = irb_block(&b);
            IrBlock *hdr_bb = irb_block(&b);
            IrBlock *probe_bb = irb_block(&b);
            IrBlock *chk_k_bb = irb_block(&b);
            IrBlock *chk_k2_bb = irb_block(&b);
            IrBlock *next_bb = irb_block(&b);
            IrBlock *hit_bb = irb_block(&b);
            if (slow_bb->id < skip_cap) skip_bb[slow_bb->id] = true;

            utf8_place_after(f, bb, uniq_bb);
            utf8_place_after(f, uniq_bb, hdr_bb);
            utf8_place_after(f, hdr_bb, probe_bb);
            utf8_place_after(f, probe_bb, chk_k_bb);
            utf8_place_after(f, chk_k_bb, chk_k2_bb);
            utf8_place_after(f, chk_k2_bb, next_bb);
            utf8_place_after(f, next_bb, hit_bb);
            utf8_place_after(f, hit_bb, cont_bb);

            /* slow_bb runs original [key copy +] begin_apply..end_apply [+ destroy] and jumps to cont_bb. */
            if (src_elem) {
                IrInst *sl_ld = ir_insert_before(ba, IR_LOAD_OP, &src_elem, 1,
                                                 &(IrAttrs){.flags = IR_F_COPY}, NULL, 0);
                if (sl_ld && sl_ld->result_count == 1) {
                    IrValue *st_ops[2] = {sl_ld->results[0], key_ad};
                    (void)ir_insert_before(ba, IR_STORE_OP, st_ops, 2,
                                           &(IrAttrs){.flags = IR_F_INIT}, NULL, 0);
                    ir_remove(key_st);
                    ir_remove(key_load);
                }
            }
            ba->at.flags |= IR_F_IMPLICIT;
            irb_at(&b, slow_bb);
            irb_br(&b, cont_bb, NULL, 0);

            /* bb: check native Dictionary storage. */
            irb_at(&b, bb);
            IrValue *d_rp = irb_inst(&b, IR_ADDRESS_TO_POINTER_OP, &dict_ad, 1, NULL, NULL, 0)->results[0];
            IrValue *d_bits_ad = irb_inst(&b, IR_POINTER_TO_ADDRESS_OP, &d_rp, 1,
                                          &(IrAttrs){.ty = i64_ty}, NULL, 0)->results[0];
            IrValue *bits = irb_load(&b, d_bits_ad, IR_F_TRIVIAL);
            IrValue *zero = irb_int(&b, i64_ty, 0);
            IrValue *one = irb_int(&b, i64_ty, 1);
            IrValue *tag_m = irb_int(&b, i64_ty, (int64_t)UINT64_C(0xC000000000000001));
            IrValue *masked = irb_inst(&b, IR_BUILTIN_OP, (IrValue *const[]){bits, tag_m}, 2,
                                       &(IrAttrs){.text = sv_from_cstr("and_Int64")}, &i64_ty, 1)->results[0];
            IrValue *is_tag = irb_inst(&b, IR_BUILTIN_OP, (IrValue *const[]){masked, zero}, 2,
                                       &(IrAttrs){.text = sv_from_cstr("cmp_ne_Int64")}, &i1_ty, 1)->results[0];
            IrValue *is_nil = irb_inst(&b, IR_BUILTIN_OP, (IrValue *const[]){bits, zero}, 2,
                                       &(IrAttrs){.text = sv_from_cstr("cmp_eq_Int64")}, &i1_ty, 1)->results[0];
            IrValue *nonnat = irb_inst(&b, IR_BUILTIN_OP, (IrValue *const[]){is_tag, is_nil}, 2,
                                       &(IrAttrs){.text = sv_from_cstr("or_Int1")}, &i1_ty, 1)->results[0];
            irb_cond_br(&b, nonnat, slow_bb, uniq_bb);

            /* uniq_bb: verify uniqueness (COW-safe) + count > 0 + small ASCII String key. */
            irb_at(&b, uniq_bb);
            IrValue *ptr_m = irb_int(&b, i64_ty, (int64_t)UINT64_C(0x0FFFFFFFFFFFFFF8));
            IrValue *ptr_i = irb_inst(&b, IR_BUILTIN_OP, (IrValue *const[]){bits, ptr_m}, 2,
                                      &(IrAttrs){.text = sv_from_cstr("and_Int64")}, &i64_ty, 1)->results[0];
            IrValue *base_p = irb_inst(&b, IR_BUILTIN_OP, &ptr_i, 1,
                                       &(IrAttrs){.text = sv_from_cstr("inttoptr_RawPointer")},
                                       &rp_ty, 1)->results[0];
            IrValue *ufn = irb_inst(&b, IR_FUNCTION_REF_OP, NULL, 0,
                                    &(IrAttrs){.func = uniq_fn}, NULL, 0)->results[0];
            IrValue *is_u = irb_inst(&b, IR_APPLY_OP, (IrValue *const[]){ufn, base_p}, 2,
                                     NULL, NULL, 0)->results[0];
            IrValue *c16 = irb_int(&b, i64_ty, 16);
            IrValue *cnt_rp = irb_inst(&b, IR_INDEX_RAW_POINTER_OP, (IrValue *const[]){base_p, c16}, 2,
                                       NULL, NULL, 0)->results[0];
            IrValue *cnt_ad = irb_inst(&b, IR_POINTER_TO_ADDRESS_OP, &cnt_rp, 1,
                                       &(IrAttrs){.ty = i64_ty}, NULL, 0)->results[0];
            IrValue *cnt = irb_load(&b, cnt_ad, IR_F_TRIVIAL);
            IrValue *nonempty = irb_inst(&b, IR_BUILTIN_OP, (IrValue *const[]){cnt, zero}, 2,
                                         &(IrAttrs){.text = sv_from_cstr("cmp_ne_Int64")}, &i1_ty, 1)->results[0];

            IrValue *k_rp = irb_inst(&b, IR_ADDRESS_TO_POINTER_OP, &borrow_key_ad, 1, NULL, NULL, 0)->results[0];
            IrValue *k_p0 = irb_inst(&b, IR_POINTER_TO_ADDRESS_OP, &k_rp, 1,
                                     &(IrAttrs){.ty = i64_ty}, NULL, 0)->results[0];
            IrValue *kw0 = irb_load(&b, k_p0, IR_F_TRIVIAL);
            IrValue *c8 = irb_int(&b, i64_ty, 8);
            IrValue *k_rp1 = irb_inst(&b, IR_INDEX_RAW_POINTER_OP, (IrValue *const[]){k_rp, c8}, 2,
                                      NULL, NULL, 0)->results[0];
            IrValue *k_p1 = irb_inst(&b, IR_POINTER_TO_ADDRESS_OP, &k_rp1, 1,
                                     &(IrAttrs){.ty = i64_ty}, NULL, 0)->results[0];
            IrValue *kw1 = irb_load(&b, k_p1, IR_F_TRIVIAL);
            IrValue *sm_m = irb_int(&b, i64_ty, (int64_t)UINT64_C(0xF000000000000000));
            IrValue *sm_e = irb_int(&b, i64_ty, (int64_t)UINT64_C(0xE000000000000000));
            IrValue *k_tag = irb_inst(&b, IR_BUILTIN_OP, (IrValue *const[]){kw1, sm_m}, 2,
                                      &(IrAttrs){.text = sv_from_cstr("and_Int64")}, &i64_ty, 1)->results[0];
            IrValue *is_sm_asc = irb_inst(&b, IR_BUILTIN_OP, (IrValue *const[]){k_tag, sm_e}, 2,
                                          &(IrAttrs){.text = sv_from_cstr("cmp_eq_Int64")}, &i1_ty, 1)->results[0];
            IrValue *ok0 = irb_inst(&b, IR_BUILTIN_OP, (IrValue *const[]){is_u, nonempty}, 2,
                                    &(IrAttrs){.text = sv_from_cstr("and_Int1")}, &i1_ty, 1)->results[0];
            irb_cond_br(&b, ok0, hdr_bb, slow_bb);

            /* hdr_bb: load header fields, hash key using exact libswiftCore Hasher. */
            irb_at(&b, hdr_bb);
            IrValue *c32 = irb_int(&b, i64_ty, 32);
            IrValue *c40 = irb_int(&b, i64_ty, 40);
            IrValue *c48 = irb_int(&b, i64_ty, 48);
            IrValue *c56 = irb_int(&b, i64_ty, 56);
            IrValue *c64 = irb_int(&b, i64_ty, 64);
            IrValue *sc_rp = irb_inst(&b, IR_INDEX_RAW_POINTER_OP, (IrValue *const[]){base_p, c32}, 2,
                                      NULL, NULL, 0)->results[0];
            IrValue *sc_ad = irb_inst(&b, IR_POINTER_TO_ADDRESS_OP, &sc_rp, 1,
                                      &(IrAttrs){.ty = i8_ty}, NULL, 0)->results[0];
            IrValue *sc8 = irb_load(&b, sc_ad, IR_F_TRIVIAL);
            IrValue *sc = irb_inst(&b, IR_BUILTIN_OP, &sc8, 1,
                                   &(IrAttrs){.text = sv_from_cstr("zext_Int8_Int64")}, &i64_ty, 1)->results[0];
            IrValue *nbkt = irb_inst(&b, IR_BUILTIN_OP, (IrValue *const[]){one, sc}, 2,
                                     &(IrAttrs){.text = sv_from_cstr("shl_Int64")}, &i64_ty, 1)->results[0];
            IrValue *bmask = irb_inst(&b, IR_BUILTIN_OP, (IrValue *const[]){nbkt, one}, 2,
                                      &(IrAttrs){.text = sv_from_cstr("sub_Int64")}, &i64_ty, 1)->results[0];
            IrValue *sd_rp = irb_inst(&b, IR_INDEX_RAW_POINTER_OP, (IrValue *const[]){base_p, c40}, 2,
                                      NULL, NULL, 0)->results[0];
            IrValue *sd_ad = irb_inst(&b, IR_POINTER_TO_ADDRESS_OP, &sd_rp, 1,
                                      &(IrAttrs){.ty = i64_ty}, NULL, 0)->results[0];
            IrValue *seed = irb_load(&b, sd_ad, IR_F_TRIVIAL);
            IrValue *kp_rp = irb_inst(&b, IR_INDEX_RAW_POINTER_OP, (IrValue *const[]){base_p, c48}, 2,
                                      NULL, NULL, 0)->results[0];
            IrValue *kp_ad = irb_inst(&b, IR_POINTER_TO_ADDRESS_OP, &kp_rp, 1,
                                      &(IrAttrs){.ty = rp_ty}, NULL, 0)->results[0];
            IrValue *keys_p = irb_load(&b, kp_ad, IR_F_TRIVIAL);
            IrValue *vp_rp = irb_inst(&b, IR_INDEX_RAW_POINTER_OP, (IrValue *const[]){base_p, c56}, 2,
                                      NULL, NULL, 0)->results[0];
            IrValue *vp_ad = irb_inst(&b, IR_POINTER_TO_ADDRESS_OP, &vp_rp, 1,
                                      &(IrAttrs){.ty = rp_ty}, NULL, 0)->results[0];
            IrValue *vals_p = irb_load(&b, vp_ad, IR_F_TRIVIAL);
            IrValue *bm_p = irb_inst(&b, IR_INDEX_RAW_POINTER_OP, (IrValue *const[]){base_p, c64}, 2,
                                     NULL, NULL, 0)->results[0];

            /* Hash key using single-call Hasher._hash for small ASCII strings
             * (<= 7 bytes: register-only _hash(seed:bytes:count:), 8..15 bytes:
             * stack _hash(seed:bytes:)), falling back to Hasher._seed +
             * String.hash(into:) + _finalize for non-small strings. */
            IrBlock *h_sm_bb = irb_block(&b);
            IrBlock *h_u64_bb = irb_block(&b);
            IrBlock *h_b16_bb = irb_block(&b);
            IrBlock *h_lg_bb = irb_block(&b);
            utf8_place_after(f, hdr_bb, h_sm_bb);
            utf8_place_after(f, h_sm_bb, h_u64_bb);
            utf8_place_after(f, h_u64_bb, h_b16_bb);
            utf8_place_after(f, h_b16_bb, h_lg_bb);
            irb_cond_br(&b, is_sm_asc, h_sm_bb, h_lg_bb);

            irb_at(&b, h_sm_bb);
            IrValue *c15 = irb_int(&b, i64_ty, 15);
            IrValue *c7 = irb_int(&b, i64_ty, 7);
            IrValue *sm_sh = irb_inst(&b, IR_BUILTIN_OP, (IrValue *const[]){kw1, c56}, 2,
                                      &(IrAttrs){.text = sv_from_cstr("lshr_Int64")}, &i64_ty, 1)->results[0];
            IrValue *sm_len = irb_inst(&b, IR_BUILTIN_OP, (IrValue *const[]){sm_sh, c15}, 2,
                                       &(IrAttrs){.text = sv_from_cstr("and_Int64")}, &i64_ty, 1)->results[0];
            IrValue *sm_cnt = irb_inst(&b, IR_BUILTIN_OP, (IrValue *const[]){sm_len, one}, 2,
                                       &(IrAttrs){.text = sv_from_cstr("add_Int64")}, &i64_ty, 1)->results[0];
            IrValue *is_u64 = irb_inst(&b, IR_BUILTIN_OP, (IrValue *const[]){sm_len, c7}, 2,
                                       &(IrAttrs){.text = sv_from_cstr("cmp_ule_Int64")}, &i1_ty, 1)->results[0];
            irb_cond_br(&b, is_u64, h_u64_bb, h_b16_bb);

            irb_at(&b, h_u64_bb);
            IrValue *c3 = irb_int(&b, i64_ty, 3);
            IrValue *cff = irb_int(&b, i64_ty, 0xFF);
            IrValue *bit_sh = irb_inst(&b, IR_BUILTIN_OP, (IrValue *const[]){sm_len, c3}, 2,
                                       &(IrAttrs){.text = sv_from_cstr("shl_Int64")}, &i64_ty, 1)->results[0];
            IrValue *delim = irb_inst(&b, IR_BUILTIN_OP, (IrValue *const[]){cff, bit_sh}, 2,
                                      &(IrAttrs){.text = sv_from_cstr("shl_Int64")}, &i64_ty, 1)->results[0];
            IrValue *w0_del = irb_inst(&b, IR_BUILTIN_OP, (IrValue *const[]){kw0, delim}, 2,
                                       &(IrAttrs){.text = sv_from_cstr("or_Int64")}, &i64_ty, 1)->results[0];
            IrValue *hufn = irb_inst(&b, IR_FUNCTION_REF_OP, NULL, 0,
                                     &(IrAttrs){.func = h_u64_fn}, NULL, 0)->results[0];
            IrValue *hv_u64 = irb_inst(&b, IR_APPLY_OP, (IrValue *const[]){hufn, seed, w0_del, sm_cnt}, 4,
                                       NULL, NULL, 0)->results[0];
            IrValue *ib_u64 = irb_inst(&b, IR_BUILTIN_OP, (IrValue *const[]){hv_u64, bmask}, 2,
                                       &(IrAttrs){.text = sv_from_cstr("and_Int64")}, &i64_ty, 1)->results[0];
            irb_br(&b, probe_bb, &ib_u64, 1);

            irb_at(&b, h_b16_bb);
            IrValue *b16_stk = irb_inst(&b, IR_ALLOC_STACK_OP, NULL, 0,
                                        &(IrAttrs){.ty = str_ty}, NULL, 0)->results[0];
            IrValue *b16_rp = irb_inst(&b, IR_ADDRESS_TO_POINTER_OP, &b16_stk, 1, NULL, NULL, 0)->results[0];
            IrValue *b16_p0 = irb_inst(&b, IR_POINTER_TO_ADDRESS_OP, &b16_rp, 1,
                                       &(IrAttrs){.ty = i64_ty}, NULL, 0)->results[0];
            irb_store(&b, kw0, b16_p0, IR_F_TRIVIAL);
            IrValue *b16_rp1 = irb_inst(&b, IR_INDEX_RAW_POINTER_OP, (IrValue *const[]){b16_rp, c8}, 2,
                                        NULL, NULL, 0)->results[0];
            IrValue *b16_p1 = irb_inst(&b, IR_POINTER_TO_ADDRESS_OP, &b16_rp1, 1,
                                       &(IrAttrs){.ty = i64_ty}, NULL, 0)->results[0];
            irb_store(&b, kw1, b16_p1, IR_F_TRIVIAL);
            IrValue *del_rp = irb_inst(&b, IR_INDEX_RAW_POINTER_OP, (IrValue *const[]){b16_rp, sm_len}, 2,
                                       NULL, NULL, 0)->results[0];
            IrValue *del_ad = irb_inst(&b, IR_POINTER_TO_ADDRESS_OP, &del_rp, 1,
                                       &(IrAttrs){.ty = i8_ty}, NULL, 0)->results[0];
            IrValue *del_b = irb_int(&b, i8_ty, (int64_t)(int8_t)-1);
            irb_store(&b, del_b, del_ad, IR_F_TRIVIAL);
            IrValue *end_rp = irb_inst(&b, IR_INDEX_RAW_POINTER_OP, (IrValue *const[]){b16_rp, sm_cnt}, 2,
                                       NULL, NULL, 0)->results[0];
            IrValue *hbfn = irb_inst(&b, IR_FUNCTION_REF_OP, NULL, 0,
                                     &(IrAttrs){.func = h_bytes_fn}, NULL, 0)->results[0];
            IrValue *hv_b16 = irb_inst(&b, IR_APPLY_OP, (IrValue *const[]){hbfn, seed, b16_rp, end_rp}, 4,
                                       NULL, NULL, 0)->results[0];
            (void)irb_inst(&b, IR_DEALLOC_STACK_OP, &b16_stk, 1, NULL, NULL, 0);
            IrValue *ib_b16 = irb_inst(&b, IR_BUILTIN_OP, (IrValue *const[]){hv_b16, bmask}, 2,
                                       &(IrAttrs){.text = sv_from_cstr("and_Int64")}, &i64_ty, 1)->results[0];
            irb_br(&b, probe_bb, &ib_b16, 1);

            /* h_lg_bb: non-small String uses Hasher._seed -> String.hash(into:) -> _finalize. */
            irb_at(&b, h_lg_bb);
            IrValue *h_stk = irb_inst(&b, IR_ALLOC_STACK_OP, NULL, 0,
                                      &(IrAttrs){.ty = hasher_ty}, NULL, 0)->results[0];
            IrValue *sfn = irb_inst(&b, IR_FUNCTION_REF_OP, NULL, 0,
                                    &(IrAttrs){.func = seed_fn}, NULL, 0)->results[0];
            (void)irb_inst(&b, IR_APPLY_OP, (IrValue *const[]){sfn, h_stk, seed}, 3, NULL, NULL, 0);
            IrValue *k_val = irb_inst(&b, IR_LOAD_BORROW_OP, &borrow_key_ad, 1, NULL, NULL, 0)->results[0];
            IrValue *hfn = irb_inst(&b, IR_FUNCTION_REF_OP, NULL, 0,
                                    &(IrAttrs){.func = hash_fn}, NULL, 0)->results[0];
            (void)irb_inst(&b, IR_APPLY_OP, (IrValue *const[]){hfn, h_stk, k_val}, 3, NULL, NULL, 0);
            (void)irb_inst(&b, IR_END_BORROW_OP, &k_val, 1, NULL, NULL, 0);
            IrValue *ffn = irb_inst(&b, IR_FUNCTION_REF_OP, NULL, 0,
                                    &(IrAttrs){.func = fin_fn}, NULL, 0)->results[0];
            IrValue *hval = irb_inst(&b, IR_APPLY_OP, (IrValue *const[]){ffn, h_stk}, 2, NULL, NULL, 0)->results[0];
            (void)irb_inst(&b, IR_DEALLOC_STACK_OP, &h_stk, 1, NULL, NULL, 0);
            IrValue *init_b = irb_inst(&b, IR_BUILTIN_OP, (IrValue *const[]){hval, bmask}, 2,
                                       &(IrAttrs){.text = sv_from_cstr("and_Int64")}, &i64_ty, 1)->results[0];
            irb_br(&b, probe_bb, &init_b, 1);

            /* probe_bb: check bitmap bit; if 0 -> miss (slow_bb), else compare key words. */
            IrValue *bkt = irb_param(&b, probe_bb, i64_ty, false, IR_NONE);
            irb_at(&b, probe_bb);
            IrValue *c6 = irb_int(&b, i64_ty, 6);
            IrValue *c63 = irb_int(&b, i64_ty, 63);
            IrValue *wi = irb_inst(&b, IR_BUILTIN_OP, (IrValue *const[]){bkt, c6}, 2,
                                   &(IrAttrs){.text = sv_from_cstr("lshr_Int64")}, &i64_ty, 1)->results[0];
            IrValue *woff = irb_inst(&b, IR_BUILTIN_OP, (IrValue *const[]){wi, c8}, 2,
                                     &(IrAttrs){.text = sv_from_cstr("mul_Int64")}, &i64_ty, 1)->results[0];
            IrValue *bm_wrp = irb_inst(&b, IR_INDEX_RAW_POINTER_OP, (IrValue *const[]){bm_p, woff}, 2,
                                       NULL, NULL, 0)->results[0];
            IrValue *bm_wad = irb_inst(&b, IR_POINTER_TO_ADDRESS_OP, &bm_wrp, 1,
                                       &(IrAttrs){.ty = i64_ty}, NULL, 0)->results[0];
            IrValue *bm_w = irb_load(&b, bm_wad, IR_F_TRIVIAL);
            IrValue *bbit = irb_inst(&b, IR_BUILTIN_OP, (IrValue *const[]){bkt, c63}, 2,
                                     &(IrAttrs){.text = sv_from_cstr("and_Int64")}, &i64_ty, 1)->results[0];
            IrValue *bsh = irb_inst(&b, IR_BUILTIN_OP, (IrValue *const[]){bm_w, bbit}, 2,
                                    &(IrAttrs){.text = sv_from_cstr("lshr_Int64")}, &i64_ty, 1)->results[0];
            IrValue *bocc = irb_inst(&b, IR_BUILTIN_OP, (IrValue *const[]){bsh, one}, 2,
                                     &(IrAttrs){.text = sv_from_cstr("and_Int64")}, &i64_ty, 1)->results[0];
            IrValue *is_occ = irb_inst(&b, IR_BUILTIN_OP, (IrValue *const[]){bocc, zero}, 2,
                                       &(IrAttrs){.text = sv_from_cstr("cmp_ne_Int64")}, &i1_ty, 1)->results[0];
            irb_cond_br(&b, is_occ, chk_k_bb, slow_bb);

            irb_at(&b, chk_k_bb);
            IrValue *koff = irb_inst(&b, IR_BUILTIN_OP, (IrValue *const[]){bkt, c16}, 2,
                                     &(IrAttrs){.text = sv_from_cstr("mul_Int64")}, &i64_ty, 1)->results[0];
            IrValue *ek_rp = irb_inst(&b, IR_INDEX_RAW_POINTER_OP, (IrValue *const[]){keys_p, koff}, 2,
                                      NULL, NULL, 0)->results[0];
            IrValue *ek_p0 = irb_inst(&b, IR_POINTER_TO_ADDRESS_OP, &ek_rp, 1,
                                      &(IrAttrs){.ty = i64_ty}, NULL, 0)->results[0];
            IrValue *ew0 = irb_load(&b, ek_p0, IR_F_TRIVIAL);
            IrValue *eq0 = irb_inst(&b, IR_BUILTIN_OP, (IrValue *const[]){ew0, kw0}, 2,
                                    &(IrAttrs){.text = sv_from_cstr("cmp_eq_Int64")}, &i1_ty, 1)->results[0];
            irb_cond_br(&b, eq0, chk_k2_bb, next_bb);

            irb_at(&b, chk_k2_bb);
            IrValue *ek_rp1 = irb_inst(&b, IR_INDEX_RAW_POINTER_OP, (IrValue *const[]){ek_rp, c8}, 2,
                                       NULL, NULL, 0)->results[0];
            IrValue *ek_p1 = irb_inst(&b, IR_POINTER_TO_ADDRESS_OP, &ek_rp1, 1,
                                      &(IrAttrs){.ty = i64_ty}, NULL, 0)->results[0];
            IrValue *ew1 = irb_load(&b, ek_p1, IR_F_TRIVIAL);
            IrValue *eq1 = irb_inst(&b, IR_BUILTIN_OP, (IrValue *const[]){ew1, kw1}, 2,
                                    &(IrAttrs){.text = sv_from_cstr("cmp_eq_Int64")}, &i1_ty, 1)->results[0];
            irb_cond_br(&b, eq1, hit_bb, next_bb);

            irb_at(&b, next_bb);
            /* Only small ASCII keys have unique bit representation on mismatch.
             * Non-small keys still take the fast path when bit-identical on hit. */
            IrBlock *step_bb = irb_block(&b);
            utf8_place_after(f, next_bb, step_bb);
            irb_cond_br(&b, is_sm_asc, step_bb, slow_bb);
            irb_at(&b, step_bb);
            IrValue *nb1 = irb_inst(&b, IR_BUILTIN_OP, (IrValue *const[]){bkt, one}, 2,
                                    &(IrAttrs){.text = sv_from_cstr("add_Int64")}, &i64_ty, 1)->results[0];
            IrValue *nb = irb_inst(&b, IR_BUILTIN_OP, (IrValue *const[]){nb1, bmask}, 2,
                                   &(IrAttrs){.text = sv_from_cstr("and_Int64")}, &i64_ty, 1)->results[0];
            irb_br(&b, probe_bb, &nb, 1);

            /* hit_bb: clone pure trivial RMW body directly against vals_p[bucket]. */
            irb_at(&b, hit_bb);
            IrValue *voff = irb_inst(&b, IR_BUILTIN_OP, (IrValue *const[]){bkt, c8}, 2,
                                     &(IrAttrs){.text = sv_from_cstr("mul_Int64")}, &i64_ty, 1)->results[0];
            IrValue *v_rp = irb_inst(&b, IR_INDEX_RAW_POINTER_OP, (IrValue *const[]){vals_p, voff}, 2,
                                     NULL, NULL, 0)->results[0];
            IrValue *fval_ad = irb_inst(&b, IR_POINTER_TO_ADDRESS_OP, &v_rp, 1,
                                        &(IrAttrs){.ty = val_ty}, NULL, 0)->results[0];
            /* Simple value map for cloned RMW ops. */
            IrValue *vmap_from[32], *vmap_to[32];
            uint32_t vmap_n = 0;
            vmap_from[vmap_n] = val_ad;
            vmap_to[vmap_n] = fval_ad;
            vmap_n++;
            for (uint32_t k = 0; k < bi_n; k++) {
                const IrInst *src = body_insts[k];
                IrValue *cops[8];
                for (uint32_t o = 0; o < src->operand_count && o < 8u; o++) {
                    IrValue *ov = src->operands[o];
                    for (uint32_t vm = 0; vm < vmap_n; vm++) {
                        if (vmap_from[vm] == ov) { ov = vmap_to[vm]; break; }
                    }
                    cops[o] = ov;
                }
                const Ty *rty[2] = {0};
                bool need_rty = (src->op == IR_BUILTIN_OP);
                for (uint32_t r = 0; r < src->result_count && r < 2u; r++) rty[r] = src->results[r]->ty;
                IrInst *ci = irb_inst(&b, src->op, cops, src->operand_count, &src->at,
                                      (need_rty && src->result_count) ? rty : NULL,
                                      need_rty ? src->result_count : 0);
                for (uint32_t r = 0; r < src->result_count && vmap_n < 32u; r++) {
                    vmap_from[vmap_n] = src->results[r];
                    vmap_to[vmap_n] = ci->results[r];
                    vmap_n++;
                }
            }
            irb_br(&b, cont_bb, NULL, 0);

            changed = true;
            rewrites++;
            break;
        }
    }
    if (changed) ir_preds(f);
    return changed;
}

/* ---- General contiguous Swift.String.UTF8View for-loop lowering ---- */

static bool utf8_is_str_utf8_getter(const IrValue *cv) {
    return cv && cv->def && cv->def->op == IR_FUNCTION_REF_OP &&
           cv->def->at.func && cv->def->at.func->symbol &&
           strcmp(cv->def->at.func->symbol, "$sSS4utf8SS8UTF8ViewVvg") == 0;
}

static bool utf8_is_idx_iter_next(const IrValue *cv) {
    return cv && cv->def && cv->def->op == IR_FUNCTION_REF_OP &&
           cv->def->at.func && cv->def->at.func->symbol &&
           strcmp(cv->def->at.func->symbol, "$ss16IndexingIteratorV4next7ElementQzSgyF") == 0;
}

static bool utf8_is_swift_string_ty(const Ty *ty) {
    if (!ty || !ty_is(ty, TY_NOMINAL)) return false;
    const Dcl *d = ty_decl(ty);
    return d && d->kind == DCL_STRUCT && d->parent &&
           sv_same_cstr(d->parent->name, "Swift") && sv_same_cstr(d->name, "String");
}

static bool utf8_is_swift_uint8_ty(const Ty *ty) {
    if (!ty || !ty_is(ty, TY_NOMINAL)) return false;
    const Dcl *d = ty_decl(ty);
    return d && d->kind == DCL_STRUCT && d->parent &&
           sv_same_cstr(d->parent->name, "Swift") && sv_same_cstr(d->name, "UInt8");
}

static bool utf8_is_safe_utf8_body_inst(const IrInst *it) {
    switch (it->op) {
    case IR_STRUCT_OP:
    case IR_STRUCT_EXTRACT_OP:
    case IR_STRUCT_ELEMENT_ADDR_OP:
    case IR_TUPLE_OP:
    case IR_TUPLE_EXTRACT_OP:
    case IR_INTEGER_LITERAL_OP:
    case IR_BEGIN_ACCESS_OP:
    case IR_END_ACCESS_OP:
    case IR_DEBUG_VALUE_OP:
        return true;
    case IR_LOAD_OP:
    case IR_STORE_OP:
        return (it->at.flags & IR_F_TRIVIAL) != 0;
    case IR_ALLOC_STACK_OP:
    case IR_DEALLOC_STACK_OP:
        return true;
    case IR_BUILTIN_OP:
        return is_pure_inline_builtin(it);
    default:
        return false;
    }
}

static bool lower_string_utf8_for_loops(IrModule *m, IrFunc *f, Arena *arena) {
    if (!m->cx || !m->cx->options || m->cx->options->optimize != ONE_LEVEL_SPEED) return false;
    if (f->blocks.count + 12u > 512u) return false;
    const Ty *i64_ty = ty_builtin(m->cx, "Int64");
    const Ty *i8_ty = ty_builtin(m->cx, "Int8");
    const Ty *i1_ty = ty_builtin(m->cx, "Int1");
    const Ty *rp_ty = ty_builtin(m->cx, "RawPointer");
    if (!i64_ty || !i8_ty || !i1_ty || !rp_ty) return false;

    ir_preds(f);
    bool changed = false;
    uint32_t rewrites = 0;
    uint32_t skip_cap = f->block_count + 128u;
    bool *skip_bb = ONE_NEW_N(arena, bool, skip_cap);

    for (uint32_t bi = 0; bi < f->blocks.count && rewrites < 8u; bi++) {
        IrBlock *pre_bb = f->blocks.items[bi];
        if (!pre_bb || (pre_bb->id < skip_cap && skip_bb[pre_bb->id])) continue;
        if (f->blocks.count + 12u > 512u) break;

        IrInst *br_pre = pre_bb->last;
        if (!br_pre || br_pre->op != IR_BR_OP || br_pre->at.succ_count != 1 ||
            br_pre->operand_count != 0)
            continue;
        IrBlock *hdr_bb = br_pre->at.succs[0].block;
            if (!hdr_bb || hdr_bb == pre_bb || hdr_bb->params.count != 0 ||
                hdr_bb->preds.count != 2 || (hdr_bb->id < skip_cap && skip_bb[hdr_bb->id]))
                continue;

        /* Match hdr_bb:
         *   %fn = function_ref @$ss16IndexingIteratorV4next7ElementQzSgyF
         *   %opt_a = alloc_stack $Optional<UInt8>
         *   apply %fn<String.UTF8View>(%opt_a, %it)
         *   %opt = load [trivial] %opt_a
         *   dealloc_stack %opt_a
         *   switch_enum %opt, case #some: body_bb, case #none: none_bb */
        IrInst *hi = hdr_bb->first;
        if (!hi || hi->op != IR_FUNCTION_REF_OP || !utf8_is_idx_iter_next(hi->results[0]))
            continue;
        IrInst *opt_alloc = hi->next;
        if (!opt_alloc || opt_alloc->op != IR_ALLOC_STACK_OP || opt_alloc->result_count != 1)
            continue;
        IrInst *next_ap = opt_alloc->next;
        if (!next_ap || next_ap->op != IR_APPLY_OP || next_ap->operand_count != 3 ||
            next_ap->operands[0] != hi->results[0] || next_ap->operands[1] != opt_alloc->results[0])
            continue;
        IrValue *iter_addr = next_ap->operands[2];
        IrInst *opt_ld = next_ap->next;
        if (!opt_ld || opt_ld->op != IR_LOAD_OP || !(opt_ld->at.flags & IR_F_TRIVIAL) ||
            opt_ld->operand_count != 1 || opt_ld->operands[0] != opt_alloc->results[0] ||
            opt_ld->result_count != 1)
            continue;
        IrInst *opt_dealloc = opt_ld->next;
        if (!opt_dealloc || opt_dealloc->op != IR_DEALLOC_STACK_OP ||
            opt_dealloc->operand_count != 1 || opt_dealloc->operands[0] != opt_alloc->results[0])
            continue;
        IrInst *sw = opt_dealloc->next;
        if (!sw || sw->op != IR_SWITCH_ENUM_OP || sw->next != NULL ||
            sw->operand_count != 1 || sw->operands[0] != opt_ld->results[0] ||
            sw->at.case_count != 2 || sw->at.succ_count != 2)
            continue;

        IrBlock *body_bb = NULL, *none_bb = NULL;
        for (uint32_t ck = 0; ck < 2; ck++) {
            const Dcl *cd = sw->at.cases[ck].decl;
            if (!cd) continue;
            if (sv_same_cstr(cd->name, "some")) body_bb = sw->at.succs[ck].block;
            else if (sv_same_cstr(cd->name, "none")) none_bb = sw->at.succs[ck].block;
        }
        if (!body_bb || !none_bb || body_bb == none_bb || body_bb == hdr_bb || none_bb == hdr_bb)
            continue;
        if (body_bb->preds.count != 1 || body_bb->preds.items[0] != hdr_bb) continue;
        if (body_bb->params.count != 1 || !utf8_is_swift_uint8_ty(body_bb->params.items[0]->ty))
            continue;
        if (body_bb->params.items[0]->is_addr || body_bb->params.items[0]->own != IR_NONE)
            continue;
        if (!body_bb->last || body_bb->last->op != IR_BR_OP || body_bb->last->at.succ_count != 1 ||
            body_bb->last->at.succs[0].block != hdr_bb || body_bb->last->operand_count != 0)
            continue;

        /* Verify body_bb only uses pure/trivial/access/local-stack ops and does not touch iter_addr. */
        bool body_ok = true;
        uint32_t body_cnt = 0;
        const IrValue *loc_allocs[16];
        bool loc_dealloc[16];
        uint32_t n_loc_alloc = 0;
        for (const IrInst *it = body_bb->first; it && it != body_bb->last; it = it->next) {
            if (++body_cnt > 96u || !utf8_is_safe_utf8_body_inst(it)) { body_ok = false; break; }
            for (uint32_t k = 0; k < it->operand_count; k++) {
                if (it->operands[k] == iter_addr) { body_ok = false; break; }
            }
            if (!body_ok) break;
            if (it->op == IR_ALLOC_STACK_OP) {
                if (it->result_count != 1 || n_loc_alloc >= 16u) { body_ok = false; break; }
                TlClass cls = tl_class(m->cx, it->results[0]->ty, f->generics);
                if (!cls.known || !cls.trivial) { body_ok = false; break; }
                loc_allocs[n_loc_alloc] = it->results[0];
                loc_dealloc[n_loc_alloc] = false;
                n_loc_alloc++;
            } else if (it->op == IR_DEALLOC_STACK_OP) {
                bool matched = false;
                for (uint32_t ak = 0; ak < n_loc_alloc; ak++) {
                    if (it->operand_count == 1 && it->operands[0] == loc_allocs[ak] && !loc_dealloc[ak]) {
                        loc_dealloc[ak] = true;
                        matched = true;
                        break;
                    }
                }
                if (!matched) { body_ok = false; break; }
            }
        }
        for (uint32_t ak = 0; ak < n_loc_alloc && body_ok; ak++) {
            if (!loc_dealloc[ak]) { body_ok = false; break; }
            uint32_t in_uses = 0;
            for (const IrInst *it = body_bb->first; it && it != body_bb->last; it = it->next) {
                for (uint32_t k = 0; k < it->operand_count; k++) {
                    if (it->operands[k] == loc_allocs[ak]) in_uses++;
                }
            }
            if (in_uses != loc_allocs[ak]->uses) { body_ok = false; break; }
        }
        if (!body_ok) continue;

        /* Accept either none_bb == exit_bb directly or trampoline none_bb -> exit_bb,
         * starting with destroy_addr %iter; dealloc_stack %iter. */
        if (none_bb->preds.count != 1 || none_bb->preds.items[0] != hdr_bb ||
            none_bb->params.count != 0)
            continue;
        IrBlock *exit_bb = none_bb;
        if (none_bb->first == none_bb->last && none_bb->last->op == IR_BR_OP &&
            none_bb->last->at.succ_count == 1 && none_bb->last->operand_count == 0) {
            exit_bb = none_bb->last->at.succs[0].block;
            if (!exit_bb || exit_bb->preds.count != 1 || exit_bb->preds.items[0] != none_bb ||
                exit_bb->params.count != 0)
                continue;
        }
        IrInst *ex_dest = exit_bb->first;
        if (!ex_dest || ex_dest->op != IR_DESTROY_ADDR_OP || ex_dest->operand_count != 1 ||
            ex_dest->operands[0] != iter_addr)
            continue;
        IrInst *ex_dealloc = ex_dest->next;
        if (!ex_dealloc || ex_dealloc->op != IR_DEALLOC_STACK_OP || ex_dealloc->operand_count != 1 ||
            ex_dealloc->operands[0] != iter_addr || !ex_dealloc->next)
            continue;

        /* Match the iterator setup sequence at the tail of pre_bb:
         *   (A) original: it_alloc; u8_fn; u8_ap; wm; u8_alloc; u8_store; mk_ap; u8_dealloc; br_pre
         *   (B) inlined String.utf8: wm; u8_alloc; u8_store(%u8_val); mk_ap; u8_dealloc; br_pre */
        IrInst *u8_dealloc = br_pre->prev;
        if (!u8_dealloc || u8_dealloc->op != IR_DEALLOC_STACK_OP || u8_dealloc->operand_count != 1)
            continue;
        IrValue *u8_tmp = u8_dealloc->operands[0];
        IrInst *mk_ap = u8_dealloc->prev;
        if (!mk_ap || (mk_ap->at.flags & IR_F_IMPLICIT) ||
            mk_ap->op != IR_APPLY_OP || mk_ap->operand_count != 3 ||
            mk_ap->operands[1] != iter_addr || mk_ap->operands[2] != u8_tmp)
            continue;
        IrInst *u8_store = mk_ap->prev;
        if (!u8_store || u8_store->op != IR_STORE_OP || u8_store->operand_count != 2 ||
            u8_store->operands[1] != u8_tmp)
            continue;
        IrValue *u8_val = u8_store->operands[0];
        IrInst *u8_alloc = u8_store->prev;
        if (!u8_alloc || u8_alloc->op != IR_ALLOC_STACK_OP || u8_alloc->results[0] != u8_tmp)
            continue;
        IrInst *wm = u8_alloc->prev;
        if (!wm || wm->op != IR_WITNESS_METHOD_OP || wm->results[0] != mk_ap->operands[0] ||
            !wm->at.decl || !sv_same_cstr(wm->at.decl->name, "makeIterator"))
            continue;

        bool inlined_view = false;
        IrInst *u8_ap = wm->prev;
        IrInst *u8_fn = NULL;
        IrInst *it_alloc = NULL;
        IrValue *str_v = NULL;
        if (u8_ap && u8_ap->op == IR_APPLY_OP && u8_ap->operand_count == 2 &&
            u8_ap->result_count == 1 && u8_ap->results[0] == u8_val &&
            utf8_is_str_utf8_getter(u8_ap->operands[0])) {
            str_v = u8_ap->operands[1];
            if (!str_v || str_v->is_addr || !utf8_is_swift_string_ty(str_v->ty) ||
                (str_v->own != IR_OWNED && str_v->own != IR_GUARANTEED))
                continue;
            u8_fn = u8_ap->prev;
            if (!u8_fn || u8_fn->op != IR_FUNCTION_REF_OP || u8_fn->results[0] != u8_ap->operands[0])
                continue;
            it_alloc = u8_fn->prev;
            if (!it_alloc || it_alloc->op != IR_ALLOC_STACK_OP || it_alloc->results[0] != iter_addr)
                continue;
        } else {
            /* Form (B): inlined String.UTF8View (same 16-byte _StringGuts layout as String). */
            const Ty *vt = u8_val ? u8_val->ty : NULL;
            const Dcl *vd = (vt && ty_is(vt, TY_NOMINAL)) ? ty_decl(vt) : NULL;
            const Dcl *vp = vd ? dcl_nominal(m->cx, vd->parent) : NULL;
            bool is_u8_view = (vd && sv_same_cstr(vd->name, "UTF8View") &&
                               vp && sv_same_cstr(vp->name, "String") &&
                               vp->parent && sv_same_cstr(vp->parent->name, "Swift"));
            if (!is_u8_view || u8_val->is_addr ||
                (u8_val->own != IR_OWNED && u8_val->own != IR_GUARANTEED))
                continue;
            if (u8_val->own == IR_OWNED && u8_val->uses != 1u) continue;
            if (!iter_addr || !iter_addr->def || iter_addr->def->op != IR_ALLOC_STACK_OP)
                continue;
            if (!utf8_is_swift_string_ty(u8_val->ty)) {
                /* Wait: also reject if u8_val is a guaranteed value used in body_bb. */
                if (u8_val->own == IR_GUARANTEED) {
                    bool uv_in_body = false;
                    for (const IrInst *it = body_bb->first; it && it != body_bb->last; it = it->next) {
                        for (uint32_t k = 0; k < it->operand_count; k++) {
                            if (it->operands[k] == u8_val) { uv_in_body = true; break; }
                        }
                        if (uv_in_body) break;
                    }
                    if (uv_in_body) continue;
                }
            }
            inlined_view = true;
            str_v = u8_val;
        }
        if (iter_addr->uses != 4u) continue; /* mk_ap, next_ap, ex_dest, ex_dealloc */

        const Ty *u8_ty = body_bb->params.items[0]->ty;
        const Ty *str_ty = str_v->ty;

        IrB b = {.m = m, .f = f, .block = pre_bb, .loc = wm->loc, .scope = wm->scope, .implicit = true};

        IrBlock *slow_pre_bb = irb_block(&b);
        IrBlock *fast_sm_bb = irb_block(&b);
        IrBlock *fast_lg_bb = irb_block(&b);
        IrBlock *fast_hdr_bb = irb_block(&b);
        IrBlock *fast_body_bb = irb_block(&b);
        IrBlock *fast_exit_bb = irb_block(&b);
        IrBlock *exit_cont_bb = utf8_split_block(&b, exit_bb, ex_dealloc->next);

        if (fast_hdr_bb->id < skip_cap) skip_bb[fast_hdr_bb->id] = true;
        if (fast_body_bb->id < skip_cap) skip_bb[fast_body_bb->id] = true;
        if (slow_pre_bb->id < skip_cap) skip_bb[slow_pre_bb->id] = true;
        if (hdr_bb->id < skip_cap) skip_bb[hdr_bb->id] = true;

        utf8_place_after(f, pre_bb, fast_sm_bb);
        utf8_place_after(f, fast_sm_bb, fast_lg_bb);
        utf8_place_after(f, fast_lg_bb, fast_hdr_bb);
        utf8_place_after(f, fast_hdr_bb, fast_body_bb);
        utf8_place_after(f, fast_body_bb, fast_exit_bb);
        utf8_place_after(f, fast_exit_bb, exit_cont_bb);

        /* Move slow iterator setup into slow_pre_bb. */
        mk_ap->at.flags |= IR_F_IMPLICIT;
        IrInst *slow_seq[8] = {it_alloc, u8_fn, u8_ap, wm, u8_alloc, u8_store, mk_ap, u8_dealloc};
        uint32_t slow_start = inlined_view ? 3u : 0u;
        for (uint32_t k = slow_start; k < 8u; k++) utf8_detach(slow_seq[k]);
        utf8_detach(br_pre);

        /* pre_bb: inspect (_countAndFlagsBits, _object) without retaining when
         * `str_v` is guaranteed OR owned and never consumed/mutated inside the loop
         * (loop body is pure/call-free, so `str_v` remains live throughout). */
        bool str_used_in_body = false;
        if (str_v->own == IR_OWNED) {
            for (const IrInst *it = body_bb->first; it && it != body_bb->last; it = it->next) {
                for (uint32_t k = 0; k < it->operand_count; k++) {
                    if (it->operands[k] == str_v) { str_used_in_body = true; break; }
                }
                if (str_used_in_body) break;
            }
        }
        bool borrow_str = (str_v->own == IR_GUARANTEED ||
                           (str_v->own == IR_OWNED && !str_used_in_body));
        irb_at(&b, pre_bb);
        IrValue *str_tmp = irb_inst(&b, IR_ALLOC_STACK_OP, NULL, 0,
                                    &(IrAttrs){.ty = str_ty}, NULL, 0)->results[0];
        IrValue *str_ref = str_tmp;
        IrValue *str_sb = NULL;
        if (borrow_str) {
            str_sb = irb_inst(&b, IR_STORE_BORROW_OP,
                              (IrValue *const[]){str_v, str_tmp}, 2, NULL, NULL, 0)->results[0];
            str_ref = str_sb;
        } else {
            IrValue *str_cp = irb_copy(&b, str_v);
            irb_store(&b, str_cp, str_tmp, IR_F_INIT);
        }
        IrValue *s_rp = irb_inst(&b, IR_ADDRESS_TO_POINTER_OP, &str_ref, 1, NULL, NULL, 0)->results[0];
        IrValue *w0_ad = irb_inst(&b, IR_POINTER_TO_ADDRESS_OP, &s_rp, 1,
                                  &(IrAttrs){.ty = i64_ty}, NULL, 0)->results[0];
        IrValue *w0 = irb_inst(&b, IR_LOAD_OP, &w0_ad, 1,
                               &(IrAttrs){.flags = IR_F_TRIVIAL}, NULL, 0)->results[0];
        IrValue *off8 = irb_int(&b, i64_ty, 8);
        IrValue *w1_rp = irb_inst(&b, IR_INDEX_RAW_POINTER_OP, (IrValue *const[]){s_rp, off8}, 2,
                                  NULL, NULL, 0)->results[0];
        IrValue *w1_ad = irb_inst(&b, IR_POINTER_TO_ADDRESS_OP, &w1_rp, 1,
                                  &(IrAttrs){.ty = i64_ty}, NULL, 0)->results[0];
        IrValue *w1 = irb_inst(&b, IR_LOAD_OP, &w1_ad, 1,
                               &(IrAttrs){.flags = IR_F_TRIVIAL}, NULL, 0)->results[0];

        IrValue *zero = irb_int(&b, i64_ty, 0);
        IrValue *sm_mask = irb_int(&b, i64_ty, (int64_t)UINT64_C(0x2000000000000000));
        IrValue *sm_bits = irb_inst(&b, IR_BUILTIN_OP, (IrValue *const[]){w1, sm_mask}, 2,
                                    &(IrAttrs){.text = sv_from_cstr("and_Int64")}, &i64_ty, 1)->results[0];
        IrValue *is_sm = irb_inst(&b, IR_BUILTIN_OP, (IrValue *const[]){sm_bits, zero}, 2,
                                  &(IrAttrs){.text = sv_from_cstr("cmp_ne_Int64")}, &i1_ty, 1)->results[0];

        IrBlock *check_lg_bb = irb_block(&b);
        utf8_place_after(f, pre_bb, check_lg_bb);
        irb_cond_br(&b, is_sm, fast_sm_bb, check_lg_bb);

        /* check_lg_bb: large contiguous tail-allocated check:
         *   (w1 & 0x7000_0000_0000_0000) == 0 && (w0 & 0x1000_0000_0000_0000) != 0 */
        irb_at(&b, check_lg_bb);
        IrValue *lg_bad_m = irb_int(&b, i64_ty, (int64_t)UINT64_C(0x7000000000000000));
        IrValue *lg_bad_b = irb_inst(&b, IR_BUILTIN_OP, (IrValue *const[]){w1, lg_bad_m}, 2,
                                     &(IrAttrs){.text = sv_from_cstr("and_Int64")}, &i64_ty, 1)->results[0];
        IrValue *not_bad = irb_inst(&b, IR_BUILTIN_OP, (IrValue *const[]){lg_bad_b, zero}, 2,
                                    &(IrAttrs){.text = sv_from_cstr("cmp_eq_Int64")}, &i1_ty, 1)->results[0];
        IrValue *tail_m = irb_int(&b, i64_ty, (int64_t)UINT64_C(0x1000000000000000));
        IrValue *tail_b = irb_inst(&b, IR_BUILTIN_OP, (IrValue *const[]){w0, tail_m}, 2,
                                   &(IrAttrs){.text = sv_from_cstr("and_Int64")}, &i64_ty, 1)->results[0];
        IrValue *is_tail = irb_inst(&b, IR_BUILTIN_OP, (IrValue *const[]){tail_b, zero}, 2,
                                    &(IrAttrs){.text = sv_from_cstr("cmp_ne_Int64")}, &i1_ty, 1)->results[0];
        IrValue *is_lg_ok = irb_inst(&b, IR_BUILTIN_OP, (IrValue *const[]){not_bad, is_tail}, 2,
                                     &(IrAttrs){.text = sv_from_cstr("and_Int1")}, &i1_ty, 1)->results[0];
        irb_cond_br(&b, is_lg_ok, fast_lg_bb, slow_pre_bb);

        /* fast_hdr_bb(%i: Int64, %ptr: RawPointer, %cnt: Int64) */
        IrValue *p_idx = irb_param(&b, fast_hdr_bb, i64_ty, false, IR_NONE);
        IrValue *p_ptr = irb_param(&b, fast_hdr_bb, rp_ty, false, IR_NONE);
        IrValue *p_cnt = irb_param(&b, fast_hdr_bb, i64_ty, false, IR_NONE);

        /* fast_sm_bb: count = (w1 >> 56) & 0xF, ptr = s_rp */
        irb_at(&b, fast_sm_bb);
        IrValue *sh56 = irb_int(&b, i64_ty, 56);
        IrValue *sm_sh = irb_inst(&b, IR_BUILTIN_OP, (IrValue *const[]){w1, sh56}, 2,
                                  &(IrAttrs){.text = sv_from_cstr("lshr_Int64")}, &i64_ty, 1)->results[0];
        IrValue *m_f = irb_int(&b, i64_ty, 0xF);
        IrValue *sm_cnt = irb_inst(&b, IR_BUILTIN_OP, (IrValue *const[]){sm_sh, m_f}, 2,
                                   &(IrAttrs){.text = sv_from_cstr("and_Int64")}, &i64_ty, 1)->results[0];
        irb_br(&b, fast_hdr_bb, (IrValue *const[]){zero, s_rp, sm_cnt}, 3);

        /* fast_lg_bb: count = w0 & 0x0000FFFFFFFFFFFF, ptr = (w1 & 0x00FFFFFFFFFFFFFF) + 32 */
        irb_at(&b, fast_lg_bb);
        IrValue *cnt_m = irb_int(&b, i64_ty, (int64_t)UINT64_C(0x0000FFFFFFFFFFFF));
        IrValue *lg_cnt = irb_inst(&b, IR_BUILTIN_OP, (IrValue *const[]){w0, cnt_m}, 2,
                                   &(IrAttrs){.text = sv_from_cstr("and_Int64")}, &i64_ty, 1)->results[0];
        IrValue *obj_m = irb_int(&b, i64_ty, (int64_t)UINT64_C(0x00FFFFFFFFFFFFFF));
        IrValue *obj_i = irb_inst(&b, IR_BUILTIN_OP, (IrValue *const[]){w1, obj_m}, 2,
                                  &(IrAttrs){.text = sv_from_cstr("and_Int64")}, &i64_ty, 1)->results[0];
        IrValue *obj_rp = irb_inst(&b, IR_BUILTIN_OP, &obj_i, 1,
                                   &(IrAttrs){.text = sv_from_cstr("inttoptr_RawPointer")},
                                   &rp_ty, 1)->results[0];
        IrValue *off32 = irb_int(&b, i64_ty, 32);
        IrValue *lg_ptr = irb_inst(&b, IR_INDEX_RAW_POINTER_OP, (IrValue *const[]){obj_rp, off32}, 2,
                                   NULL, NULL, 0)->results[0];
        irb_br(&b, fast_hdr_bb, (IrValue *const[]){zero, lg_ptr, lg_cnt}, 3);

        /* fast_hdr_bb: loop header */
        irb_at(&b, fast_hdr_bb);
        IrValue *lt = irb_inst(&b, IR_BUILTIN_OP, (IrValue *const[]){p_idx, p_cnt}, 2,
                               &(IrAttrs){.text = sv_from_cstr("cmp_slt_Int64")}, &i1_ty, 1)->results[0];
        irb_cond_br(&b, lt, fast_body_bb, fast_exit_bb);

        /* fast_body_bb: load byte, clone body_bb, step index */
        irb_at(&b, fast_body_bb);
        IrValue *b_rp = irb_inst(&b, IR_INDEX_RAW_POINTER_OP, (IrValue *const[]){p_ptr, p_idx}, 2,
                                 NULL, NULL, 0)->results[0];
        IrValue *b_ad = irb_inst(&b, IR_POINTER_TO_ADDRESS_OP, &b_rp, 1,
                                 &(IrAttrs){.ty = i8_ty}, NULL, 0)->results[0];
        IrValue *b_raw = irb_inst(&b, IR_LOAD_OP, &b_ad, 1,
                                  &(IrAttrs){.flags = IR_F_TRIVIAL}, NULL, 0)->results[0];
        IrValue *b_u8 = irb_inst(&b, IR_STRUCT_OP, &b_raw, 1,
                                 &(IrAttrs){.ty = u8_ty}, NULL, 0)->results[0];

        uint32_t vcap = f->value_count;
        IrValue **vmap = ONE_NEW_N(arena, IrValue *, vcap ? vcap : 1);
        vmap[body_bb->params.items[0]->id] = b_u8;
        for (const IrInst *it = body_bb->first; it && it != body_bb->last; it = it->next) {
            IrValue **ops = it->operand_count ? ONE_NEW_N(arena, IrValue *, it->operand_count) : NULL;
            for (uint32_t k = 0; k < it->operand_count; k++) {
                IrValue *ov = it->operands[k];
                ops[k] = (ov->id < vcap && vmap[ov->id]) ? vmap[ov->id] : ov;
            }
            const Ty **rtypes = NULL;
            uint32_t rcount = 0;
            if (it->op == IR_BUILTIN_OP && it->result_count) {
                rtypes = ONE_NEW_N(arena, const Ty *, it->result_count);
                for (uint32_t r = 0; r < it->result_count; r++) rtypes[r] = it->results[r]->ty;
                rcount = it->result_count;
            }
            IrAttrs cat = it->at;
            if (it->op == IR_ALLOC_STACK_OP) cat.decl = NULL;
            IrInst *ni = irb_inst(&b, it->op, ops, it->operand_count, &cat, rtypes, rcount);
            ni->at.flags = (ni->at.flags & ~IR_F_IMPLICIT) | (it->at.flags & IR_F_IMPLICIT);
            for (uint32_t r = 0; r < it->result_count; r++) {
                vmap[it->results[r]->id] = ni->results[r];
            }
        }
        IrValue *one = irb_int(&b, i64_ty, 1);
        IrValue *next_i = irb_inst(&b, IR_BUILTIN_OP, (IrValue *const[]){p_idx, one}, 2,
                                   &(IrAttrs){.text = sv_from_cstr("add_Int64")}, &i64_ty, 1)->results[0];
        irb_br(&b, fast_hdr_bb, (IrValue *const[]){next_i, p_ptr, p_cnt}, 3);

        /* fast_exit_bb: release copy/borrow of String (and consumed UTF8View) and jump to exit_cont_bb. */
        irb_at(&b, fast_exit_bb);
        if (str_sb) (void)irb_inst(&b, IR_END_BORROW_OP, &str_sb, 1, NULL, NULL, 0);
        else irb_destroy_addr(&b, str_tmp);
        (void)irb_inst(&b, IR_DEALLOC_STACK_OP, &str_tmp, 1, NULL, NULL, 0);
        if (inlined_view && str_v->own == IR_OWNED)
            (void)irb_inst(&b, IR_DESTROY_VALUE_OP, &str_v, 1, NULL, NULL, 0);
        irb_br(&b, exit_cont_bb, NULL, 0);

        /* slow_pre_bb: release copy/borrow first (LIFO!), then run original iterator setup. */
        irb_at(&b, slow_pre_bb);
        if (str_sb) (void)irb_inst(&b, IR_END_BORROW_OP, &str_sb, 1, NULL, NULL, 0);
        else irb_destroy_addr(&b, str_tmp);
        (void)irb_inst(&b, IR_DEALLOC_STACK_OP, &str_tmp, 1, NULL, NULL, 0);
        for (uint32_t k = slow_start; k < 8u; k++) utf8_append(slow_pre_bb, slow_seq[k]);
        utf8_append(slow_pre_bb, br_pre);

        /* exit_bb: destroy & dealloc slow iterator, jump to exit_cont_bb. */
        irb_at(&b, exit_bb);
        irb_br(&b, exit_cont_bb, NULL, 0);

        changed = true;
        rewrites++;
        ir_preds(f);
        continue;
    }
    return changed;
}

/* ---- General contiguous Swift.Array<T> for-loop lowering ---- */

static bool utf8_is_safe_arr_for_body_inst(const IrInst *it) {
    /* Allow general loop body ops (including begin_apply/end_apply/apply/alloc_stack
     * /copy_value/destroy_value) — disallow terminators, yields, and raw ops. */
    if (ir_op_info[it->op].flags & (IR_OPF_TERM | IR_OPF_RAW)) return false;
    return it->op != IR_YIELD_OP && !opens_type(it->op);
}

static bool utf8_is_safe_arr_for_term(const IrInst *it) {
    if (!it) return false;
    return it->op == IR_BR_OP || it->op == IR_COND_BR_OP || it->op == IR_SWITCH_ENUM_OP;
}

static IrInst *utf8_clone_inst_mapped(IrB *b, Arena *arena, const IrInst *src,
                                      IrValue *const *vmap, uint32_t vcap,
                                      IrBlock *const *bmap, uint32_t bcap) {
    uint32_t nops = src->operand_count;
    IrValue **ops = nops ? ONE_NEW_N(arena, IrValue *, nops) : NULL;
    for (uint32_t k = 0; k < nops; k++) {
        IrValue *ov = src->operands[k];
        if (!ov) return NULL;
        ops[k] = (ov->id < vcap && vmap[ov->id]) ? vmap[ov->id] : ov;
    }
    IrAttrs at = src->at;
    if (at.succ_count) {
        IrSucc *succs = ONE_NEW_N(arena, IrSucc, at.succ_count);
        for (uint32_t s = 0; s < at.succ_count; s++) {
            const IrBlock *ob = at.succs[s].block;
            if (!ob || ob->id >= bcap || !bmap[ob->id]) return NULL;
            succs[s] = at.succs[s];
            succs[s].block = bmap[ob->id];
        }
        at.succs = succs;
    }
    const Ty **rtypes = NULL;
    uint32_t rcount = 0;
    if (src->op == IR_BUILTIN_OP && src->result_count) {
        rtypes = ONE_NEW_N(arena, const Ty *, src->result_count);
        for (uint32_t r = 0; r < src->result_count; r++) rtypes[r] = src->results[r]->ty;
        rcount = src->result_count;
    }
    IrInst *ni = irb_inst(b, src->op, ops, nops, &at, rtypes, rcount);
    if (!ni || ni->result_count != src->result_count) return NULL;
    ni->at.flags = (ni->at.flags & ~IR_F_IMPLICIT) | (src->at.flags & IR_F_IMPLICIT);
    return ni;
}

static bool lower_array_for_loops(IrModule *m, IrFunc *f, Arena *arena) {
    if (!m->cx || !m->cx->options || m->cx->options->optimize != ONE_LEVEL_SPEED) return false;
    if (f->blocks.count + 14u > 512u) return false;
    const Ty *i64_ty = ty_builtin(m->cx, "Int64");
    const Ty *i1_ty = ty_builtin(m->cx, "Int1");
    const Ty *rp_ty = ty_builtin(m->cx, "RawPointer");
    if (!i64_ty || !i1_ty || !rp_ty) return false;

    ir_preds(f);
    bool changed = false;
    uint32_t rewrites = 0;
    uint32_t skip_cap = f->block_count + 128u;
    bool *skip_bb = ONE_NEW_N(arena, bool, skip_cap);

    for (uint32_t bi = 0; bi < f->blocks.count && rewrites < 8u; bi++) {
        IrBlock *pre_bb = f->blocks.items[bi];
        if (!pre_bb || (pre_bb->id < skip_cap && skip_bb[pre_bb->id])) continue;
        if (f->blocks.count + 10u > 512u) break;

        IrInst *br_pre = pre_bb->last;
        if (!br_pre || br_pre->op != IR_BR_OP || br_pre->at.succ_count != 1 ||
            br_pre->operand_count != 0)
            continue;
        IrBlock *hdr_bb = br_pre->at.succs[0].block;
            if (!hdr_bb || hdr_bb == pre_bb || hdr_bb->params.count != 0 ||
                hdr_bb->preds.count != 2 || (hdr_bb->id < skip_cap && skip_bb[hdr_bb->id]))
                continue;

        /* Match hdr_bb:
         *   %fn = function_ref @$ss16IndexingIteratorV4next7ElementQzSgyF
         *   %opt_a = alloc_stack $Optional<T>
         *   apply %fn<Array<T>>(%opt_a, %it)
         *   %opt = load [take|trivial] %opt_a
         *   dealloc_stack %opt_a
         *   switch_enum %opt, case #some: body_bb, case #none: none_bb */
        IrInst *hi = hdr_bb->first;
        if (!hi || hi->op != IR_FUNCTION_REF_OP || !utf8_is_idx_iter_next(hi->results[0]))
            continue;
        IrInst *opt_alloc = hi->next;
        if (!opt_alloc || opt_alloc->op != IR_ALLOC_STACK_OP || opt_alloc->result_count != 1)
            continue;
        IrInst *next_ap = opt_alloc->next;
        if (!next_ap || next_ap->op != IR_APPLY_OP || next_ap->operand_count != 3 ||
            next_ap->operands[0] != hi->results[0] || next_ap->operands[1] != opt_alloc->results[0])
            continue;
        IrValue *iter_addr = next_ap->operands[2];
        IrInst *opt_ld = next_ap->next;
        if (!opt_ld || opt_ld->op != IR_LOAD_OP ||
            !(opt_ld->at.flags & (IR_F_TRIVIAL | IR_F_TAKE)) ||
            opt_ld->operand_count != 1 || opt_ld->operands[0] != opt_alloc->results[0] ||
            opt_ld->result_count != 1)
            continue;
        IrInst *opt_dealloc = opt_ld->next;
        if (!opt_dealloc || opt_dealloc->op != IR_DEALLOC_STACK_OP ||
            opt_dealloc->operand_count != 1 || opt_dealloc->operands[0] != opt_alloc->results[0])
            continue;
        IrInst *sw = opt_dealloc->next;
        if (!sw || sw->op != IR_SWITCH_ENUM_OP || sw->next != NULL ||
            sw->operand_count != 1 || sw->operands[0] != opt_ld->results[0] ||
            sw->at.case_count != 2 || sw->at.succ_count != 2)
            continue;

        IrBlock *body_bb = NULL, *none_bb = NULL;
        for (uint32_t ck = 0; ck < 2; ck++) {
            const Dcl *cd = sw->at.cases[ck].decl;
            if (!cd) continue;
            if (sv_same_cstr(cd->name, "some")) body_bb = sw->at.succs[ck].block;
            else if (sv_same_cstr(cd->name, "none")) none_bb = sw->at.succs[ck].block;
        }
        if (!body_bb || !none_bb || body_bb == none_bb || body_bb == hdr_bb || none_bb == hdr_bb)
            continue;
        if (body_bb->preds.count != 1 || body_bb->preds.items[0] != hdr_bb) continue;
        if (body_bb->params.count != 1 || body_bb->params.items[0]->is_addr) continue;

        bool is_single_blk = (body_bb->last && body_bb->last->op == IR_BR_OP &&
                              body_bb->last->at.succ_count == 1 &&
                              body_bb->last->at.succs[0].block == hdr_bb &&
                              body_bb->last->operand_count == 0);

        const Ty *elem_ty = body_bb->params.items[0]->ty;
        IrOwn elem_own = body_bb->params.items[0]->own;
        TlClass ec = tl_class(m->cx, elem_ty, f->generics);
        if (!ec.known || (!ec.trivial && elem_own != IR_OWNED)) continue;

        /* Collect loop body blocks: single block or single-entry multi-block natural loop. */
        uint32_t bcap_l = f->block_count ? f->block_count : 1u;
        uint32_t vcap_l = f->value_count ? f->value_count : 1u;
        bool *in_loop = NULL;
        IrBlock **loop_blks = NULL;
        uint32_t loop_cnt = 0;
        IrBlock **src_blks = NULL;

        if (is_single_blk) {
            bool body_ok = true;
            uint32_t body_cnt = 0;
            int32_t stk_depth = 0;
            for (const IrInst *it = body_bb->first; it && it != body_bb->last; it = it->next) {
                if (++body_cnt > 48u || !utf8_is_safe_arr_for_body_inst(it)) { body_ok = false; break; }
                if (it->op == IR_ALLOC_STACK_OP) stk_depth++;
                else if (it->op == IR_DEALLOC_STACK_OP) { if (--stk_depth < 0) { body_ok = false; break; } }
                for (uint32_t k = 0; k < it->operand_count; k++) {
                    if (it->operands[k] == iter_addr) { body_ok = false; break; }
                }
                if (!body_ok) break;
            }
            if (!body_ok || stk_depth != 0) continue;
        } else {
            IrDom *dom = ir_dom(f, arena);
            if (!dom) continue;
            in_loop = ONE_NEW_N(arena, bool, bcap_l);
            loop_blks = ONE_NEW_N(arena, IrBlock *, 32u);
            in_loop[hdr_bb->id] = true;
            bool ok_l = true;
            for (uint32_t p = 0; p < hdr_bb->preds.count && ok_l; p++) {
                IrBlock *pb = hdr_bb->preds.items[p];
                if (pb == pre_bb) continue;
                if (!pb || pb->id >= bcap_l || !ir_dominates(dom, body_bb, pb)) {
                    ok_l = false; break;
                }
                if (!in_loop[pb->id]) {
                    if (loop_cnt >= 24u) { ok_l = false; break; }
                    in_loop[pb->id] = true;
                    loop_blks[loop_cnt++] = pb;
                }
            }
            for (uint32_t q = 0; q < loop_cnt && ok_l; q++) {
                IrBlock *cur = loop_blks[q];
                for (uint32_t p = 0; p < cur->preds.count && ok_l; p++) {
                    IrBlock *pb = cur->preds.items[p];
                    if (!pb || pb->id >= bcap_l) { ok_l = false; break; }
                    if (pb == hdr_bb) continue;
                    if (!ir_dominates(dom, body_bb, pb)) { ok_l = false; break; }
                    if (!in_loop[pb->id]) {
                        if (loop_cnt >= 24u) { ok_l = false; break; }
                        in_loop[pb->id] = true;
                        loop_blks[loop_cnt++] = pb;
                    }
                }
            }
            if (!ok_l || loop_cnt == 0 || !in_loop[body_bb->id]) continue;
            if (f->blocks.count + loop_cnt + 12u > 512u) continue;
            if ((none_bb->id < bcap_l && in_loop[none_bb->id])) continue;

            /* Verify instructions, terminators, no escaping defs, no external deallocs. */
            bool *is_loc = ONE_NEW_N(arena, bool, vcap_l);
            uint32_t total_insns = 0;
            for (uint32_t q = 0; q < loop_cnt && ok_l; q++) {
                IrBlock *cur = loop_blks[q];
                if (!cur->last || !utf8_is_safe_arr_for_term(cur->last)) { ok_l = false; break; }
                for (uint32_t s = 0; s < cur->last->at.succ_count && ok_l; s++) {
                    IrBlock *sb = cur->last->at.succs[s].block;
                    if (!sb || sb->id >= bcap_l) { ok_l = false; break; }
                    if (sb == hdr_bb) {
                        if (cur->last->op != IR_BR_OP || cur->last->at.succ_count != 1 ||
                            cur->last->operand_count != 0) {
                            ok_l = false; break;
                        }
                    } else if (!in_loop[sb->id]) {
                        ok_l = false; break;
                    }
                }
                for (const IrInst *it = cur->first; it && it != cur->last && ok_l; it = it->next) {
                    if (++total_insns > 160u || !utf8_is_safe_arr_for_body_inst(it)) {
                        ok_l = false; break;
                    }
                    if (it->op == IR_ALLOC_STACK_OP && it->result_count == 1 && it->results[0]->id < vcap_l)
                        is_loc[it->results[0]->id] = true;
                    for (uint32_t k = 0; k < it->operand_count; k++) {
                        if (it->operands[k] == iter_addr) { ok_l = false; break; }
                    }
                }
            }
            for (uint32_t q = 0; q < loop_cnt && ok_l; q++) {
                for (const IrInst *it = loop_blks[q]->first; it && ok_l; it = it->next) {
                    if (it->op == IR_DEALLOC_STACK_OP && it->operand_count == 1) {
                        IrValue *av = it->operands[0];
                        if (!av || av->id >= vcap_l || !is_loc[av->id]) ok_l = false;
                    }
                }
            }
            for (uint32_t b2 = 0; b2 < f->blocks.count && ok_l; b2++) {
                IrBlock *ob = f->blocks.items[b2];
                if (ob->id < bcap_l && in_loop[ob->id]) continue;
                for (const IrInst *it = ob->first; it && ok_l; it = it->next) {
                    for (uint32_t k = 0; k < it->operand_count; k++) {
                        IrValue *ov = it->operands[k];
                        IrBlock *db = value_def_bb(ov);
                        if (db && db != hdr_bb && db->id < bcap_l && in_loop[db->id]) {
                            ok_l = false; break;
                        }
                    }
                }
            }
            if (!ok_l) continue;
            uint32_t ord_cnt = 0;
            IrBlock *const *ord = ir_order(f, arena, &ord_cnt);
            src_blks = ONE_NEW_N(arena, IrBlock *, loop_cnt);
            uint32_t sc = 0;
            for (uint32_t oi = 0; oi < ord_cnt; oi++) {
                IrBlock *ob = ord[oi];
                if (ob != hdr_bb && ob->id < bcap_l && in_loop[ob->id]) src_blks[sc++] = ob;
            }
            if (sc != loop_cnt) continue;
        }

        /* Accept either none_bb == exit_bb or trampoline none_bb -> exit_bb. */
        if (none_bb->preds.count != 1 || none_bb->preds.items[0] != hdr_bb ||
            none_bb->params.count != 0)
            continue;
        IrBlock *exit_bb = none_bb;
        if (none_bb->first == none_bb->last && none_bb->last->op == IR_BR_OP &&
            none_bb->last->at.succ_count == 1 && none_bb->last->operand_count == 0) {
            exit_bb = none_bb->last->at.succs[0].block;
            if (!exit_bb || exit_bb->preds.count != 1 || exit_bb->preds.items[0] != none_bb ||
                exit_bb->params.count != 0)
                continue;
        }
        IrInst *ex_dest = exit_bb->first;
        if (!ex_dest || ex_dest->op != IR_DESTROY_ADDR_OP || ex_dest->operand_count != 1 ||
            ex_dest->operands[0] != iter_addr)
            continue;
        IrInst *ex_dealloc = ex_dest->next;
        if (!ex_dealloc || ex_dealloc->op != IR_DEALLOC_STACK_OP || ex_dealloc->operand_count != 1 ||
            ex_dealloc->operands[0] != iter_addr || !ex_dealloc->next)
            continue;

        /* Match pre_bb tail:
         *   %it = alloc_stack $IndexingIterator<Array<T>>
         *   %wm = witness_method $Array<T>, #Sequence.makeIterator
         *   %arr_tmp = alloc_stack $Array<T>
         *   %arr_cp = copy_value %arr_v
         *   store %arr_cp to [init] %arr_tmp
         *   apply %wm<Array<T>>(%it, %arr_tmp)
         *   dealloc_stack %arr_tmp
         *   br hdr_bb */
        IrInst *arr_dealloc = br_pre->prev;
        if (!arr_dealloc || arr_dealloc->op != IR_DEALLOC_STACK_OP || arr_dealloc->operand_count != 1)
            continue;
        IrValue *arr_tmp = arr_dealloc->operands[0];
        IrInst *mk_ap = arr_dealloc->prev;
        if (!mk_ap || (mk_ap->at.flags & IR_F_IMPLICIT) ||
            mk_ap->op != IR_APPLY_OP || mk_ap->operand_count != 3 ||
            mk_ap->operands[1] != iter_addr || mk_ap->operands[2] != arr_tmp)
            continue;
        IrInst *arr_store = mk_ap->prev;
        if (!arr_store || arr_store->op != IR_STORE_OP || arr_store->operand_count != 2 ||
            arr_store->operands[1] != arr_tmp)
            continue;
        IrValue *arr_cp = arr_store->operands[0];
        if (!arr_cp || !arr_cp->def || arr_cp->def->op != IR_COPY_VALUE_OP ||
            arr_cp->def->operand_count != 1 || arr_cp->def != arr_store->prev)
            continue;
        IrInst *cp_inst = arr_cp->def;
        IrValue *arr_v = cp_inst->operands[0];
        IrInst *arr_alloc = cp_inst->prev;
        if (!arr_alloc || arr_alloc->op != IR_ALLOC_STACK_OP || arr_alloc->results[0] != arr_tmp)
            continue;
        IrInst *wm = arr_alloc->prev;
        if (!wm || wm->op != IR_WITNESS_METHOD_OP || wm->results[0] != mk_ap->operands[0] ||
            !wm->at.decl || !sv_same_cstr(wm->at.decl->name, "makeIterator"))
            continue;
        IrInst *it_alloc = wm->prev;
        if (!it_alloc || it_alloc->op != IR_ALLOC_STACK_OP || it_alloc->results[0] != iter_addr)
            continue;
        if (iter_addr->uses != 4u) continue;
        if (!arr_v || arr_v->is_addr || (arr_v->own != IR_OWNED && arr_v->own != IR_GUARANTEED))
            continue;

        Utf8ArrChain ch = {0};
        if (!utf8_resolve_arr_chain_ex(m->cx, f->generics, arr_v->ty, NULL, elem_ty, false, &ch))
            continue;

        IrB b = {.m = m, .f = f, .block = pre_bb, .loc = mk_ap->loc, .scope = mk_ap->scope, .implicit = true};

        IrBlock *slow_pre_bb = irb_block(&b);
        IrBlock *fast_setup_bb = irb_block(&b);
        IrBlock *fast_hdr_bb = irb_block(&b);
        IrBlock *fast_body_bb = irb_block(&b);
        IrBlock *fast_exit_bb = irb_block(&b);
        IrBlock *exit_cont_bb = utf8_split_block(&b, exit_bb, ex_dealloc->next);

        if (fast_hdr_bb->id < skip_cap) skip_bb[fast_hdr_bb->id] = true;
        if (fast_body_bb->id < skip_cap) skip_bb[fast_body_bb->id] = true;
        if (slow_pre_bb->id < skip_cap) skip_bb[slow_pre_bb->id] = true;
        if (hdr_bb->id < skip_cap) skip_bb[hdr_bb->id] = true;

        utf8_place_after(f, pre_bb, fast_setup_bb);
        utf8_place_after(f, fast_setup_bb, fast_hdr_bb);
        utf8_place_after(f, fast_hdr_bb, fast_body_bb);
        utf8_place_after(f, fast_body_bb, fast_exit_bb);
        utf8_place_after(f, fast_exit_bb, exit_cont_bb);

        /* Move slow iterator setup into slow_pre_bb. */
        mk_ap->at.flags |= IR_F_IMPLICIT;
        IrInst *slow_seq[7] = {it_alloc, wm, arr_alloc, cp_inst, arr_store, mk_ap, arr_dealloc};
        for (uint32_t k = 0; k < 7u; k++) utf8_detach(slow_seq[k]);
        utf8_detach(br_pre);

        /* pre_bb: hold an owned copy of Array<T> on stack for the entire loop (LIFO-safe). */
        irb_at(&b, pre_bb);
        IrValue *keep_ad = irb_inst(&b, IR_ALLOC_STACK_OP, NULL, 0,
                                    &(IrAttrs){.ty = arr_v->ty}, NULL, 0)->results[0];
        IrValue *keep_cp = irb_copy(&b, arr_v);
        irb_store(&b, keep_cp, keep_ad, IR_F_INIT);

        IrValue *buf_ad = irb_inst(&b, IR_STRUCT_ELEMENT_ADDR_OP, &keep_ad, 1,
                                   &(IrAttrs){.decl = ch.buffer_field}, NULL, 0)->results[0];
        IrValue *sto_ad = irb_inst(&b, IR_STRUCT_ELEMENT_ADDR_OP, &buf_ad, 1,
                                   &(IrAttrs){.decl = ch.storage_field}, NULL, 0)->results[0];
        IrValue *raw_ad = irb_inst(&b, IR_STRUCT_ELEMENT_ADDR_OP, &sto_ad, 1,
                                   &(IrAttrs){.decl = ch.raw_field}, NULL, 0)->results[0];
        IrValue *raw_rp = irb_inst(&b, IR_ADDRESS_TO_POINTER_OP, &raw_ad, 1, NULL, NULL, 0)->results[0];
        IrValue *bits_ad = irb_inst(&b, IR_POINTER_TO_ADDRESS_OP, &raw_rp, 1,
                                    &(IrAttrs){.ty = i64_ty}, NULL, 0)->results[0];
        IrValue *bits = irb_inst(&b, IR_LOAD_OP, &bits_ad, 1,
                                 &(IrAttrs){.flags = IR_F_TRIVIAL}, NULL, 0)->results[0];
        IrValue *zero = irb_int(&b, i64_ty, 0);
        IrValue *tag_m = irb_int(&b, i64_ty, (int64_t)UINT64_C(0xC000000000000001));
        IrValue *masked = irb_inst(&b, IR_BUILTIN_OP, (IrValue *const[]){bits, tag_m}, 2,
                                   &(IrAttrs){.text = sv_from_cstr("and_Int64")}, &i64_ty, 1)->results[0];
        IrValue *is_tag = irb_inst(&b, IR_BUILTIN_OP, (IrValue *const[]){masked, zero}, 2,
                                   &(IrAttrs){.text = sv_from_cstr("cmp_ne_Int64")}, &i1_ty, 1)->results[0];
        IrValue *is_nil = irb_inst(&b, IR_BUILTIN_OP, (IrValue *const[]){bits, zero}, 2,
                                   &(IrAttrs){.text = sv_from_cstr("cmp_eq_Int64")}, &i1_ty, 1)->results[0];
        IrValue *nonnat = irb_inst(&b, IR_BUILTIN_OP, (IrValue *const[]){is_tag, is_nil}, 2,
                                   &(IrAttrs){.text = sv_from_cstr("or_Int1")}, &i1_ty, 1)->results[0];
        irb_cond_br(&b, nonnat, slow_pre_bb, fast_setup_bb);

        /* fast_setup_bb: extract native data_ad and count. */
        irb_at(&b, fast_setup_bb);
        IrValue *ptr_m = irb_int(&b, i64_ty, (int64_t)UINT64_C(0x0FFFFFFFFFFFFFF8));
        IrValue *ptr_i = irb_inst(&b, IR_BUILTIN_OP, (IrValue *const[]){bits, ptr_m}, 2,
                                  &(IrAttrs){.text = sv_from_cstr("and_Int64")}, &i64_ty, 1)->results[0];
        IrValue *base_p = irb_inst(&b, IR_BUILTIN_OP, &ptr_i, 1,
                                   &(IrAttrs){.text = sv_from_cstr("inttoptr_RawPointer")},
                                   &rp_ty, 1)->results[0];
        IrValue *off16 = irb_int(&b, i64_ty, 16);
        IrValue *cnt_rp = irb_inst(&b, IR_INDEX_RAW_POINTER_OP, (IrValue *const[]){base_p, off16}, 2,
                                   NULL, NULL, 0)->results[0];
        IrValue *cnt_ad = irb_inst(&b, IR_POINTER_TO_ADDRESS_OP, &cnt_rp, 1,
                                   &(IrAttrs){.ty = i64_ty}, NULL, 0)->results[0];
        IrValue *cnt_v = irb_inst(&b, IR_LOAD_OP, &cnt_ad, 1,
                                  &(IrAttrs){.flags = IR_F_TRIVIAL}, NULL, 0)->results[0];
        IrValue *off32 = irb_int(&b, i64_ty, 32);
        IrValue *data_rp = irb_inst(&b, IR_INDEX_RAW_POINTER_OP, (IrValue *const[]){base_p, off32}, 2,
                                    NULL, NULL, 0)->results[0];
        IrValue *data_ad = irb_inst(&b, IR_POINTER_TO_ADDRESS_OP, &data_rp, 1,
                                    &(IrAttrs){.ty = elem_ty}, NULL, 0)->results[0];
        /* fast_hdr_bb(%i: Int64) */
        IrValue *p_idx = irb_param(&b, fast_hdr_bb, i64_ty, false, IR_NONE);
        irb_br(&b, fast_hdr_bb, &zero, 1);

        irb_at(&b, fast_hdr_bb);
        IrValue *lt = irb_inst(&b, IR_BUILTIN_OP, (IrValue *const[]){p_idx, cnt_v}, 2,
                               &(IrAttrs){.text = sv_from_cstr("cmp_slt_Int64")}, &i1_ty, 1)->results[0];
        irb_cond_br(&b, lt, fast_body_bb, fast_exit_bb);

        /* Check whether a non-trivial element is only borrowed & destroyed (never
         * consumed @owned), so we can emit `load_borrow` + `end_borrow` instead of
         * `load [copy]` + `destroy_value` (zero retain/release/value-witness copy!). */
        bool use_load_borrow = false;
        bool use_mb_borrow = false;
        uint32_t mb_skip_cap = vcap_l;
        bool *mb_skip_inst = NULL;
        IrValue **mb_alias = NULL;
        if (!ec.trivial && elem_own == IR_OWNED && is_single_blk) {
            IrValue *ep = body_bb->params.items[0];
            bool b_ok = (ep->uses > 0);
            uint32_t ndest = 0;
            for (const IrInst *it = body_bb->first; it && it != body_bb->last && b_ok; it = it->next) {
                for (uint32_t k = 0; k < it->operand_count; k++) {
                    if (it->operands[k] != ep) continue;
                    if (it->op == IR_DESTROY_VALUE_OP && it->operand_count == 1 && k == 0) {
                        ndest++;
                    } else if (it->op == IR_DEBUG_VALUE_OP || it->op == IR_FIX_LIFETIME_OP) {
                        /* ok */
                    } else if (it->op == IR_APPLY_OP) {
                        uint32_t own = ir_own_operands(it);
                        if (own != it->operand_count || k < 1 || k >= own) { b_ok = false; break; }
                        const IrSig *sig = ir_call_sig(m->cx, it, f->generics);
                        if (!sig) { b_ok = false; break; }
                        uint32_t fp = ir_sig_first_param(sig);
                        uint32_t ai = k - 1u;
                        if (ai < fp || (ai - fp) >= sig->param_count ||
                            sig->params[ai - fp].conv != IR_IN_GUARANTEED) {
                            b_ok = false; break;
                        }
                    } else {
                        b_ok = false; break;
                    }
                }
            }
            if (b_ok && ndest == 1) use_load_borrow = true;
        } else if (!ec.trivial && elem_own == IR_OWNED && !is_single_blk) {
            /* Multi-block borrow check (e.g. `for (k, val) in pairs` with nested loop):
             * allow `elem` to be borrowed -> tuple/struct extracted -> copied into
             * values that are ONLY used by guaranteed calls, store_borrow, debug/fix,
             * or destroy_value within the loop body. Keep `load_borrow` open until
             * the backedge to `fast_hdr_bb` (LIFO-safe since `keep_ad` owns the Array). */
            IrValue *ep = body_bb->params.items[0];
            bool b_ok = (ep->uses > 0);
            uint32_t n_ep_dest = 0;
            bool *is_bb_tok = ONE_NEW_N(arena, bool, vcap_l);
            bool *is_ext_g = ONE_NEW_N(arena, bool, vcap_l);
            bool *is_copy_g = ONE_NEW_N(arena, bool, vcap_l);
            IrValue **copy_src = ONE_NEW_N(arena, IrValue *, vcap_l);
            for (uint32_t q = 0; q < loop_cnt && b_ok; q++) {
                for (const IrInst *it = src_blks[q]->first; it && b_ok; it = it->next) {
                    if (it->op == IR_BEGIN_BORROW_OP && it->operand_count == 1 &&
                        it->operands[0] == ep && it->result_count == 1 && it->results[0]->id < vcap_l) {
                        is_bb_tok[it->results[0]->id] = true;
                    } else if ((it->op == IR_TUPLE_EXTRACT_OP || it->op == IR_STRUCT_EXTRACT_OP) &&
                               it->operand_count == 1 && it->result_count == 1 &&
                               it->operands[0]->id < vcap_l &&
                               (it->operands[0] == ep || is_bb_tok[it->operands[0]->id]) &&
                               it->results[0]->own == IR_GUARANTEED &&
                               it->results[0]->id < vcap_l) {
                        is_ext_g[it->results[0]->id] = true;
                    } else if (it->op == IR_COPY_VALUE_OP && it->operand_count == 1 &&
                               it->result_count == 1 && it->operands[0]->id < vcap_l &&
                               (it->operands[0] == ep || is_ext_g[it->operands[0]->id]) &&
                               it->results[0]->own == IR_OWNED &&
                               it->results[0]->id < vcap_l) {
                        is_copy_g[it->results[0]->id] = true;
                        copy_src[it->results[0]->id] = it->operands[0];
                    }
                }
            }
            for (uint32_t q = 0; q < loop_cnt && b_ok; q++) {
                for (const IrInst *it = src_blks[q]->first; it && b_ok; it = it->next) {
                    for (uint32_t k = 0; k < it->operand_count; k++) {
                        IrValue *ov = it->operands[k];
                        if (!ov || ov->id >= vcap_l) continue;
                        if (ov == ep) {
                            if (it->op == IR_DESTROY_VALUE_OP && it->operand_count == 1 && k == 0) n_ep_dest++;
                            else if (it->op == IR_BEGIN_BORROW_OP && k == 0) {}
                            else if ((it->op == IR_TUPLE_EXTRACT_OP || it->op == IR_STRUCT_EXTRACT_OP) && k == 0) {}
                            else if (it->op == IR_COPY_VALUE_OP && k == 0) {}
                            else if (it->op == IR_DEBUG_VALUE_OP || it->op == IR_FIX_LIFETIME_OP) {}
                            else { b_ok = false; break; }
                        } else if (is_bb_tok[ov->id]) {
                            if (it->op == IR_END_BORROW_OP && it->operand_count == 1 && k == 0) {}
                            else if ((it->op == IR_TUPLE_EXTRACT_OP || it->op == IR_STRUCT_EXTRACT_OP) && k == 0) {}
                            else if (it->op == IR_DEBUG_VALUE_OP || it->op == IR_FIX_LIFETIME_OP) {}
                            else { b_ok = false; break; }
                        } else if (is_ext_g[ov->id]) {
                            if (it->op == IR_COPY_VALUE_OP && k == 0) {}
                            else if (it->op == IR_STORE_BORROW_OP && k == 0) {}
                            else if (it->op == IR_DEBUG_VALUE_OP || it->op == IR_FIX_LIFETIME_OP) {}
                            else if (it->op == IR_APPLY_OP) {
                                uint32_t own = ir_own_operands(it);
                                const IrSig *sig = (own == it->operand_count && k >= 1 && k < own)
                                    ? ir_call_sig(m->cx, it, f->generics) : NULL;
                                uint32_t fp = sig ? ir_sig_first_param(sig) : 0;
                                uint32_t ai = k - 1u;
                                if (!sig || ai < fp || (ai - fp) >= sig->param_count ||
                                    sig->params[ai - fp].conv != IR_IN_GUARANTEED) {
                                    b_ok = false; break;
                                }
                            } else { b_ok = false; break; }
                        } else if (is_copy_g[ov->id]) {
                            if (it->op == IR_DESTROY_VALUE_OP && it->operand_count == 1 && k == 0) {}
                            else if (it->op == IR_STORE_BORROW_OP && k == 0) {}
                            else if (it->op == IR_DEBUG_VALUE_OP || it->op == IR_FIX_LIFETIME_OP) {}
                            else if (it->op == IR_APPLY_OP) {
                                uint32_t own = ir_own_operands(it);
                                const IrSig *sig = (own == it->operand_count && k >= 1 && k < own)
                                    ? ir_call_sig(m->cx, it, f->generics) : NULL;
                                uint32_t fp = sig ? ir_sig_first_param(sig) : 0;
                                uint32_t ai = k - 1u;
                                if (!sig || ai < fp || (ai - fp) >= sig->param_count ||
                                    sig->params[ai - fp].conv != IR_IN_GUARANTEED) {
                                    b_ok = false; break;
                                }
                            } else { b_ok = false; break; }
                        }
                    }
                }
            }
            if (b_ok && n_ep_dest >= 1) {
                use_load_borrow = true;
                use_mb_borrow = true;
                mb_skip_inst = ONE_NEW_N(arena, bool, mb_skip_cap);
                mb_alias = ONE_NEW_N(arena, IrValue *, mb_skip_cap);
                for (uint32_t vid = 0; vid < vcap_l; vid++) {
                    if (is_bb_tok[vid]) mb_alias[vid] = ep;
                    else if (is_copy_g[vid]) mb_alias[vid] = copy_src[vid];
                    if (is_bb_tok[vid] || is_copy_g[vid]) mb_skip_inst[vid] = true;
                }
            }
        }

        /* fast_body_bb: load/borrow element, clone body_bb, step idx. */
        irb_at(&b, fast_body_bb);
        IrValue *elem_ad = irb_inst(&b, IR_INDEX_ADDR_OP, (IrValue *const[]){data_ad, p_idx}, 2,
                                    NULL, NULL, 0)->results[0];
        IrValue *elem_v = NULL;
        if (use_load_borrow) {
            elem_v = irb_inst(&b, IR_LOAD_BORROW_OP, &elem_ad, 1, NULL, NULL, 0)->results[0];
        } else {
            uint32_t lflags = ec.trivial ? IR_F_TRIVIAL : IR_F_COPY;
            elem_v = irb_load(&b, elem_ad, lflags);
        }

        uint32_t vcap = f->value_count;
        IrValue **vmap = ONE_NEW_N(arena, IrValue *, vcap ? vcap : 1);
        IrValue *one = irb_int(&b, i64_ty, 1);
        IrValue *next_i = irb_inst(&b, IR_BUILTIN_OP, (IrValue *const[]){p_idx, one}, 2,
                                   &(IrAttrs){.text = sv_from_cstr("add_Int64")}, &i64_ty, 1)->results[0];

        if (is_single_blk) {
            vmap[body_bb->params.items[0]->id] = elem_v;
            for (const IrInst *it = body_bb->first; it && it != body_bb->last; it = it->next) {
                if (use_load_borrow && it->op == IR_DESTROY_VALUE_OP &&
                    it->operand_count == 1 && it->operands[0] == body_bb->params.items[0]) {
                    (void)irb_inst(&b, IR_END_BORROW_OP, &elem_v, 1, NULL, NULL, 0);
                    continue;
                }
                IrValue **ops = it->operand_count ? ONE_NEW_N(arena, IrValue *, it->operand_count) : NULL;
                for (uint32_t k = 0; k < it->operand_count; k++) {
                    IrValue *ov = it->operands[k];
                    ops[k] = (ov->id < vcap && vmap[ov->id]) ? vmap[ov->id] : ov;
                }
                const Ty **rtypes = NULL;
                uint32_t rcount = 0;
                if (it->op == IR_BUILTIN_OP && it->result_count) {
                    rtypes = ONE_NEW_N(arena, const Ty *, it->result_count);
                    for (uint32_t r = 0; r < it->result_count; r++) rtypes[r] = it->results[r]->ty;
                    rcount = it->result_count;
                }
                IrAttrs cat = it->at;
            if (it->op == IR_ALLOC_STACK_OP) cat.decl = NULL;
            IrInst *ni = irb_inst(&b, it->op, ops, it->operand_count, &cat, rtypes, rcount);
                ni->at.flags = (ni->at.flags & ~IR_F_IMPLICIT) | (it->at.flags & IR_F_IMPLICIT);
                for (uint32_t r = 0; r < it->result_count; r++) {
                    vmap[it->results[r]->id] = ni->results[r];
                }
            }
            irb_br(&b, fast_hdr_bb, &next_i, 1);
        } else {
            /* Clone multi-block body in precomputed dominator-respecting order. */
            IrBlock **bmap = ONE_NEW_N(arena, IrBlock *, bcap_l);
            IrBlock *prev_pl = fast_body_bb;
            for (uint32_t q = 0; q < loop_cnt; q++) {
                IrBlock *ob = src_blks[q];
                IrBlock *nb = irb_block(&b);
                bmap[ob->id] = nb;
                if (nb->id < skip_cap) skip_bb[nb->id] = true;
                utf8_place_after(f, prev_pl, nb);
                prev_pl = nb;
                if (ob == body_bb) {
                    vmap[ob->params.items[0]->id] = elem_v;
                } else {
                    for (uint32_t p = 0; p < ob->params.count; p++) {
                        IrValue *opm = ob->params.items[p];
                        vmap[opm->id] = irb_param(&b, nb, opm->ty, opm->is_addr, opm->own);
                    }
                }
            }
            irb_at(&b, fast_body_bb);
            irb_br(&b, bmap[body_bb->id], NULL, 0);

            for (uint32_t q = 0; q < loop_cnt; q++) {
                IrBlock *ob = src_blks[q];
                irb_at(&b, bmap[ob->id]);
                for (const IrInst *it = ob->first; it; it = it->next) {
                    if (use_mb_borrow) {
                        if (it->result_count == 1 && it->results[0]->id < mb_skip_cap &&
                            mb_skip_inst[it->results[0]->id]) {
                            IrValue *src_a = mb_alias[it->results[0]->id];
                            vmap[it->results[0]->id] = (src_a && src_a->id < vcap && vmap[src_a->id])
                                ? vmap[src_a->id] : src_a;
                            continue;
                        }
                        if (it->op == IR_DESTROY_VALUE_OP && it->operand_count == 1 &&
                            it->operands[0]->id < mb_skip_cap &&
                            (it->operands[0] == body_bb->params.items[0] ||
                             mb_skip_inst[it->operands[0]->id])) {
                            continue;
                        }
                        if (it->op == IR_END_BORROW_OP && it->operand_count == 1 &&
                            it->operands[0]->id < mb_skip_cap &&
                            mb_skip_inst[it->operands[0]->id]) {
                            continue;
                        }
                    }
                    if (it->op == IR_BR_OP && it->at.succ_count == 1 &&
                        it->at.succs[0].block == hdr_bb) {
                        if (use_mb_borrow) (void)irb_inst(&b, IR_END_BORROW_OP, &elem_v, 1, NULL, NULL, 0);
                        irb_br(&b, fast_hdr_bb, &next_i, 1);
                        continue;
                    }
                    IrInst *ni = utf8_clone_inst_mapped(&b, arena, it, vmap, vcap, bmap, bcap_l);
                    if (!ni) { f->refused = true; return false; }
                    for (uint32_t r = 0; r < it->result_count; r++)
                        vmap[it->results[r]->id] = ni->results[r];
                }
            }
        }

        /* fast_exit_bb: release loop's Array copy and jump to exit_cont_bb. */
        irb_at(&b, fast_exit_bb);
        irb_destroy_addr(&b, keep_ad);
        (void)irb_inst(&b, IR_DEALLOC_STACK_OP, &keep_ad, 1, NULL, NULL, 0);
        irb_br(&b, exit_cont_bb, NULL, 0);

        /* slow_pre_bb: release keep_ad first (LIFO!), then run original iterator setup. */
        irb_at(&b, slow_pre_bb);
        irb_destroy_addr(&b, keep_ad);
        (void)irb_inst(&b, IR_DEALLOC_STACK_OP, &keep_ad, 1, NULL, NULL, 0);
        for (uint32_t k = 0; k < 7u; k++) utf8_append(slow_pre_bb, slow_seq[k]);
        utf8_append(slow_pre_bb, br_pre);

        /* exit_bb: destroy & dealloc slow iterator, jump to exit_cont_bb. */
        irb_at(&b, exit_bb);
        irb_br(&b, exit_cont_bb, NULL, 0);

        changed = true;
        rewrites++;
        ir_preds(f);
        continue;
    }
    return changed;
}

static bool presize_loop_appended_arrays(IrModule *m, IrFunc *f, Arena *arena) {
    (void)arena;
    if (!m->cx || !m->cx->options || m->cx->options->optimize != ONE_LEVEL_SPEED) return false;
    const Ty *i64_ty = ty_builtin(m->cx, "Int64");
    const Ty *word_ty = ty_builtin(m->cx, "Word");
    if (!i64_ty || !word_ty) return false;

    bool changed = false;
    uint32_t rewrites = 0;
    for (uint32_t bi = 0; bi < f->blocks.count && rewrites < 16u; bi++) {
        IrBlock *bb = f->blocks.items[bi];
        for (IrInst *call = bb->first; call && rewrites < 16u; call = call->next) {
            if ((call->at.flags & IR_F_IMPLICIT) || call->op != IR_APPLY_OP ||
                call->operand_count != 2 || call->result_count != 2)
                continue;
            if (!utf8_is_func_sym(call->operands[0],
                                 "$ss27_allocateUninitializedArrayySayxG_BptBwlF"))
                continue;
            if (!call->next) continue;
            uint64_t init_n = 0;
            if (!get_int_lit(call->operands[1], &init_n) || init_n != 0) continue;
            IrValue *arr_v = call->results[0];
            IrValue *ptr_v = call->results[1];
            if (!arr_v || !ptr_v || ptr_v->uses != 0 || arr_v->uses != 1u) continue;
            if (!call->at.subs || !call->at.subs->sig ||
                call->at.subs->sig->param_count != 1 || !call->at.subs->types[0])
                continue;
            const Ty *elem_ty = call->at.subs->types[0];
            const TlInfo *info = tl_info(m->cx, elem_ty, f->generics);
            if (!info || !info->is.known || !info->fixed || info->size == 0 || info->align > 16u)
                continue;

            /* Must be stored directly to a local alloc_stack slot. */
            IrInst *st = NULL;
            for (IrInst *it = call->next; it; it = it->next) {
                if (it->op == IR_STORE_OP && (it->at.flags & IR_F_INIT) &&
                    it->operand_count == 2 && it->operands[0] == arr_v) {
                    st = it;
                    break;
                }
                if (it->op == IR_DEBUG_VALUE_OP) continue;
                break;
            }
            if (!st || !st->operands[1]->def || st->operands[1]->def->op != IR_ALLOC_STACK_OP)
                continue;
            IrValue *slot = st->operands[1];

            /* Count Array.append calls targeting `slot` (including lowered slow_bb).
             * Skip if `slot` is already re-assigned (e.g. lowered reserveCapacity) or
             * calls reserveCapacity. */
            uint32_t append_calls = 0;
            bool has_loop_append = false;
            bool has_reserve = false;
            for (uint32_t b2 = 0; b2 < f->blocks.count && !has_reserve; b2++) {
                IrBlock *cb = f->blocks.items[b2];
                for (IrInst *it = cb->first; it; it = it->next) {
                    if (it->op == IR_STORE_OP && it != st && it->operand_count == 2) {
                        IrValue *tgt = it->operands[1];
                        while (tgt && tgt->def && tgt->def->op == IR_BEGIN_ACCESS_OP &&
                               tgt->def->operand_count == 1)
                            tgt = tgt->def->operands[0];
                        if (tgt == slot) { has_reserve = true; break; }
                    }
                    if (it->op != IR_APPLY_OP || it->operand_count < 2) continue;
                    const IrValue *cv = it->operands[0];
                    if (!cv || !cv->def || cv->def->op != IR_FUNCTION_REF_OP ||
                        !cv->def->at.func || !cv->def->at.func->symbol)
                        continue;
                    const char *sym = cv->def->at.func->symbol;
                    if (strstr(sym, "reserveCapacity")) {
                        IrValue *tgt = it->operands[it->operand_count - 1];
                        while (tgt && tgt->def && tgt->def->op == IR_BEGIN_ACCESS_OP &&
                               tgt->def->operand_count == 1)
                            tgt = tgt->def->operands[0];
                        if (tgt == slot) { has_reserve = true; break; }
                    }
                    if (it->operand_count != 3) continue;
                    if (strcmp(sym, "$sSa6appendyyxnF") != 0) continue;
                    IrValue *tgt = it->operands[2];
                    while (tgt && tgt->def && tgt->def->op == IR_BEGIN_ACCESS_OP &&
                           tgt->def->operand_count == 1)
                        tgt = tgt->def->operands[0];
                    if (tgt != slot) continue;
                    append_calls++;
                    if (cb != bb) has_loop_append = true;
                }
            }
            if (has_reserve || append_calls == 0 || (!has_loop_append && append_calls < 2u))
                continue;

            const char *cap_str = (info->is.trivial && info->size == 1u) ? "32" :
                                  (info->is.trivial && info->size <= 8u) ? "16" :
                                  (info->size > 64u) ? "4" : "8";
            IrInst *cap_i = ir_insert_before(call, IR_INTEGER_LITERAL_OP, NULL, 0,
                                             &(IrAttrs){.ty = call->operands[1]->ty,
                                                        .text = sv_from_cstr(cap_str)},
                                             NULL, 0);
            if (!cap_i || cap_i->result_count != 1) continue;
            IrValue *cap_v = cap_i->results[0];
            call->operands[1]->uses--;
            call->operands[1] = cap_v;
            cap_v->uses++;

            /* Immediately zero `_ContiguousArrayStorage.count` at `ptr_v - 16`. */
            IrInst *after = call->next;
            IrInst *neg16_i = ir_insert_before(after, IR_INTEGER_LITERAL_OP, NULL, 0,
                                               &(IrAttrs){.ty = i64_ty, .text = sv_from_cstr("-16")},
                                               NULL, 0);
            IrValue *neg16 = neg16_i->results[0];
            IrInst *cnt_rp_i = ir_insert_before(after, IR_INDEX_RAW_POINTER_OP,
                                                (IrValue *const[]){ptr_v, neg16}, 2,
                                                NULL, NULL, 0);
            IrValue *cnt_rp = cnt_rp_i->results[0];
            IrInst *cnt_ad_i = ir_insert_before(after, IR_POINTER_TO_ADDRESS_OP,
                                                &cnt_rp, 1, &(IrAttrs){.ty = i64_ty}, NULL, 0);
            IrValue *cnt_ad = cnt_ad_i->results[0];
            IrInst *zero_i = ir_insert_before(after, IR_INTEGER_LITERAL_OP, NULL, 0,
                                              &(IrAttrs){.ty = i64_ty, .text = sv_from_cstr("0")},
                                              NULL, 0);
            IrValue *zero = zero_i->results[0];
            (void)ir_insert_before(after, IR_STORE_OP,
                                   (IrValue *const[]){zero, cnt_ad}, 2,
                                   &(IrAttrs){.flags = IR_F_TRIVIAL}, NULL, 0);
            call->at.flags |= IR_F_IMPLICIT;
            changed = true;
            rewrites++;
        }
    }
    /* Only emit count-zeroing once; check block budget. */
    return changed;
}

static bool utf8_is_swift_substring_ty(const Ty *ty);

static bool utf8_is_swift_substring_utf8view_ty(const Ty *ty) {
    if (!ty || !ty_is(ty, TY_NOMINAL)) return false;
    const Dcl *d = ty_decl(ty);
    if (!d || d->kind != DCL_STRUCT || !d->parent || !sv_same_cstr(d->name, "UTF8View"))
        return false;
    const Dcl *p = d->parent;
    if (p->kind == DCL_STRUCT && p->parent &&
        sv_same_cstr(p->parent->name, "Swift") && sv_same_cstr(p->name, "Substring"))
        return true;
    /* In imported SDK images Substring.UTF8View sits inside an extension of Substring. */
    return p->kind == DCL_EXTENSION && p->parent && sv_same_cstr(p->parent->name, "Swift");
}

IrUtf8SliceOp ir_opt_utf8_slice_op(const IrInst *call) {
    if (!call || call->op != IR_APPLY_OP || call->operand_count != 3) return IR_UTF8_SLICE_NONE;
    const IrInst *ref = call->operands[0]->def;
    const IrFunc *fn = ref && ref->op == IR_FUNCTION_REF_OP ? ref->at.func : NULL;
    if (!fn || !fn->symbol || !fn->decl || !fn->decl->image || fn->is_dynamic_replaceable ||
        !fn->sig || fn->sig->param_count != 2 || fn->sig->params[1].conv != IR_IN_GUARANTEED ||
        !utf8_is_swift_substring_utf8view_ty(call->operands[2]->ty)) return IR_UTF8_SLICE_NONE;
    if (fn->sig->params[0].conv == IR_INDIRECT_INOUT && !call->result_count &&
        strcmp(fn->symbol, "$sSs8UTF8ViewV9formIndex5afterySS0D0Vz_tF") == 0)
        return IR_UTF8_SLICE_STEP;
    if (fn->sig->params[0].conv != IR_IN_TRIVIAL || call->result_count != 1) return IR_UTF8_SLICE_NONE;
    if (call->results[0]->own == IR_OWNED && call->results[0]->ty == call->operands[2]->ty &&
        strcmp(fn->symbol, "$sSs8UTF8ViewVyABSnySS5IndexVGcig") == 0) return IR_UTF8_SLICE_RANGE;
    if (call->results[0]->own != IR_NONE) return IR_UTF8_SLICE_NONE;
    if (strcmp(fn->symbol, "$sSs8UTF8ViewVys5UInt8VSS5IndexVcig") == 0) return IR_UTF8_SLICE_READ;
    if (strcmp(fn->symbol, "$sSs8UTF8ViewV5index5afterSS5IndexVAF_tF") == 0) return IR_UTF8_SLICE_NEXT;
    return IR_UTF8_SLICE_NONE;
}

/* Two stored indices precede the base view. Only read the two storage
 * words directly when this layout is fixed and all offsets agree. */
static bool slice_index_layout(OneCx *cx, IrFunc *f, const Ty *view, const Ty *index,
                               const Dcl **path) {
    const TlInfo *layout = tl_info(cx, view, f->generics);
    const TlInfo *idx = tl_info(cx, index, f->generics);
    if (!layout || !layout->is.known || !layout->fixed || layout->size != 32 || layout->align != 8 ||
        !idx || !idx->is.known || !idx->is.trivial || !idx->fixed || idx->size != 8) return false;
    DclList fields;
    if (!dcl_fields(cx, ty_decl(view), &fields) || fields.count != 1 ||
        !sv_same_cstr(fields.items[0]->name, "_slice")) return false;
    if (path) path[0] = fields.items[0];
    const Ty *slice = tl_field_type(cx, view, fields.items[0], f->generics);
    if (!slice || !ty_is(slice, TY_NOMINAL) || !dcl_fields(cx, ty_decl(slice), &fields) ||
        fields.count != 3) return false;
    const char *names[] = {"_startIndex", "_endIndex", "_base"};
    for (uint32_t i = 0; i < 3; ++i) {
        uint32_t off;
        if (!sv_same_cstr(fields.items[i]->name, names[i]) ||
            !tl_field_offset(cx, slice, fields.items[i], i, f->generics, &off) || off != 8 * i ||
            (i < 2 && tl_field_type(cx, slice, fields.items[i], f->generics) != index)) return false;
        if (path && i < 2) path[i + 1] = fields.items[i];
    }
    return true;
}

static IrValue *slice_binary(IrB *b, const char *op, const Ty *out, IrValue *x, IrValue *y) {
    return irb_builtin(b, op, NULL, out, (IrValue *[]){x, y}, 2);
}

static IrValue *slice_word(IrB *b, IrValue *base, const Ty *word, int offset) {
    if (offset)
        base = irb_inst(b, IR_INDEX_RAW_POINTER_OP, (IrValue *[]){base, irb_int(b, word, offset)},
                        2, NULL, NULL, 0)->results[0];
    return irb_load(b, irb_cast(b, IR_POINTER_TO_ADDRESS_OP, base, word), IR_F_TRIVIAL);
}

/* A byte subrange keeps the same underlying view. When it immediately
 * replaces its source, keep the existing owner and update just the two
 * indices. An independent result still needs its own copy of the base. */
static bool lower_slice_range(IrModule *m, IrFunc *f, IrInst *call, IrInst *loan) {
    IrValue *src = loan->operands[0], *result = call->results[0];
    IrInst *range = call->operands[1]->def, *store = call->next->next;
    if (!range || range->op != IR_STRUCT_OP || range->operand_count != 2 ||
        result->uses != 1 || store->op != IR_STORE_OP || store->at.flags != IR_F_INIT ||
        store->operands[0] != result) return false;
    IrValue *dest = store->operands[1], *slot = dest;
    if (slot->def && slot->def->op == IR_INIT_ENUM_DATA_ADDR_OP) slot = slot->def->operands[0];
    if (!slot->def || slot->def->op != IR_ALLOC_STACK_OP || slot == src) return false;
    IrInst *after = store->next;
    bool replace = dest == slot && dest->uses == 3 && after && after->op == IR_COPY_ADDR_OP &&
                   after->at.flags == IR_F_TAKE && after->operands[0] == dest && after->operands[1] == src &&
                   after->next && after->next->op == IR_DEALLOC_STACK_OP && after->next->operands[0] == dest;
    if (replace) after = after->next;
    if (!after) return false;
    IrValue *lo = range->operands[0], *hi = range->operands[1];
    const Dcl *path[3];
    if (lo->ty != hi->ty || !slice_index_layout(m->cx, f, src->ty, lo->ty, path)) return false;

    IrBlock *bb = call->block;
    IrB b = {.m = m, .f = f, .block = bb, .loc = call->loc, .scope = call->scope, .implicit = true};
    IrBlock *join = utf8_split_block(&b, bb, after);
    IrBlock *slow = utf8_split_block(&b, bb, loan);
    IrBlock *fast = irb_block(&b);
    utf8_place_after(f, bb, fast);
    utf8_place_after(f, fast, join);
    irb_at(&b, slow);
    irb_br(&b, join, NULL, 0);

    /* Compare ordering values, excluding cached stride and alignment.
     * Leave foreign storage and encoding conversions to the accessor. */
    irb_at(&b, bb);
    const Ty *word = ty_builtin(m->cx, "Int64"), *bit = ty_builtin(m->cx, "Int1");
    IrValue *p = irb_inst(&b, IR_ADDRESS_TO_POINTER_OP, &src, 1, NULL, NULL, 0)->results[0];
    IrValue *tag = slice_word(&b, p, word, 24);
    IrValue *flag = slice_binary(&b, "and_Int64", word, tag, irb_int(&b, word, 1LL << 60));
    IrValue *native = slice_binary(&b, "cmp_eq_Int64", bit, flag, irb_int(&b, word, 0));
    IrValue *a = irb_cast(&b, IR_UNCHECKED_BITCAST_OP, lo, word);
    IrValue *z = irb_cast(&b, IR_UNCHECKED_BITCAST_OP, hi, word);
    IrValue *both = slice_binary(&b, "and_Int64", word, a, z);
    IrValue *mark = slice_binary(&b, "and_Int64", word, both, irb_int(&b, word, 4));
    IrValue *match = slice_binary(&b, "cmp_ne_Int64", bit, mark, irb_int(&b, word, 0));
    IrValue *ok = slice_binary(&b, "and_Int1", bit, native, match);
    IrValue *shift = irb_int(&b, word, 14);
    IrValue *start = slice_binary(&b, "lshr_Int64", word, slice_word(&b, p, word, 0), shift);
    IrValue *end = slice_binary(&b, "lshr_Int64", word, slice_word(&b, p, word, 8), shift);
    a = slice_binary(&b, "lshr_Int64", word, a, shift);
    z = slice_binary(&b, "lshr_Int64", word, z, shift);
    IrValue *bounds[] = {start, a, z, end};
    for (unsigned i = 0; i < 3; ++i) {
        IrValue *ordered = slice_binary(&b, "cmp_ule_Int64", bit, bounds[i], bounds[i + 1]);
        ok = slice_binary(&b, "and_Int1", bit, ok, ordered);
    }
    irb_cond_br(&b, ok, fast, slow);
    irb_at(&b, fast);
    if (!replace) irb_copy_addr(&b, src, dest, IR_F_INIT);
    IrValue *slice = irb_field(&b, replace ? src : dest, path[0]);
    irb_store(&b, lo, irb_field(&b, slice, path[1]), IR_F_ASSIGN);
    irb_store(&b, hi, irb_field(&b, slice, path[2]), IR_F_ASSIGN);
    irb_br(&b, join, NULL, 0);
    return true;
}

/* Lower a borrowed byte access without materializing the slice on the
 * fast edge. The original accessor handles conversion, foreign storage,
 * transcoding and boundary failures. */
static bool lower_slice_index(IrModule *m, IrFunc *f, Arena *arena, IrInst *call) {
    IrUtf8SliceOp op = ir_opt_utf8_slice_op(call);
    if (!op) return false;
    IrValue *view = call->operands[2], *arg = call->operands[1];
    IrInst *loan = view->def;
    if (!loan || loan != call->prev || loan->op != IR_LOAD_BORROW_OP || view->uses != 2 ||
        !call->next || call->next->op != IR_END_BORROW_OP || call->next->operands[0] != view ||
        !call->next->next) return false;
    for (uint32_t i = 0; i < f->scopes.count; ++i) {
        const IrValue *v = f->scopes.items[i]->value;
        if (v == view || (call->result_count && v == call->results[0])) return false;
    }
    if (!utf8_is_stable_local_or_param_addr(loan->operands[0])) return false;
    if (op == IR_UTF8_SLICE_RANGE) return lower_slice_range(m, f, call, loan);
    if (!slice_index_layout(m->cx, f, view->ty, arg->ty, NULL)) return false;

    const Ty *word = ty_builtin(m->cx, "Int64"), *bit = ty_builtin(m->cx, "Int1");
    IrBlock *bb = call->block;
    IrB b = {.m = m, .f = f, .block = bb, .loc = call->loc, .scope = call->scope, .implicit = true};
    IrBlock *join = utf8_split_block(&b, bb, call->next->next);
    IrBlock *slow = utf8_split_block(&b, bb, loan);
    IrBlock *fast = irb_block(&b);
    utf8_place_after(f, bb, fast);
    utf8_place_after(f, fast, join);
    IrValue *result = call->result_count ? call->results[0] : NULL;
    if (result) {
        IrValue *merged = irb_param(&b, join, result->ty, false, IR_NONE);
        IrValue **by = ONE_NEW_N(arena, IrValue *, f->value_count);
        by[result->id] = merged;
        ir_replace_uses(f, by);
    }
    irb_at(&b, slow);
    irb_br(&b, join, &result, call->result_count);

    irb_at(&b, bb);
    IrValue *addr = loan->operands[0];
    IrValue *base = irb_inst(&b, IR_ADDRESS_TO_POINTER_OP, &addr, 1, NULL, NULL, 0)->results[0];
    IrValue *tag = slice_word(&b, base, word, 24);
    IrValue *end = slice_word(&b, base, word, 8);
    IrValue *pos = arg->is_addr ? irb_load(&b, arg, IR_F_TRIVIAL) : arg;
    IrValue *raw = irb_cast(&b, IR_UNCHECKED_BITCAST_OP, pos, word);
    IrValue *zero = irb_int(&b, word, 0);
    /* Bit 2 permits UTF-8 and bits 14-15 are the transcoded offset. */
    IrValue *encoding = slice_binary(&b, "and_Int64", word, raw, irb_int(&b, word, 0xc004));
    IrValue *match = slice_binary(&b, "cmp_eq_Int64", bit, encoding, irb_int(&b, word, 4));
    bool read = op == IR_UTF8_SLICE_READ;
    IrValue *storage = slice_binary(&b, "and_Int64", word, tag, irb_int(&b, word,
                                    read ? 0x7000000000000000LL : 1LL << 60));
    IrValue *native = slice_binary(&b, "cmp_eq_Int64", bit, storage, zero);
    IrValue *ok = slice_binary(&b, "and_Int1", bit, native, match);
    IrValue *mask = irb_int(&b, word, -65536);
    IrValue *limit = slice_binary(&b, "and_Int64", word, end, mask);
    IrValue *inside = slice_binary(&b, "cmp_ult_Int64", bit, raw, limit);
    if (read) {
        IrValue *start = slice_word(&b, base, word, 0);
        IrValue *lower = slice_binary(&b, "and_Int64", word, start, irb_int(&b, word, -16384));
        IrValue *above = slice_binary(&b, "cmp_uge_Int64", bit, raw, lower);
        IrValue *flags = slice_word(&b, base, word, 16);
        IrValue *tail = slice_binary(&b, "and_Int64", word, flags, irb_int(&b, word, 1LL << 60));
        IrValue *direct = slice_binary(&b, "cmp_ne_Int64", bit, tail, zero);
        IrValue *size = slice_binary(&b, "shl_Int64", word, flags, irb_int(&b, word, 16));
        IrValue *fits = slice_binary(&b, "cmp_ult_Int64", bit, raw, size);
        inside = slice_binary(&b, "and_Int1", bit, inside, fits);
        ok = slice_binary(&b, "and_Int1", bit, ok, slice_binary(&b, "and_Int1", bit, above, direct));
    }
    irb_cond_br(&b, slice_binary(&b, "and_Int1", bit, ok, inside), fast, slow);

    irb_at(&b, fast);
    IrValue *value;
    if (read) {
        /* The slice bounds are offsets in the original tail allocation. */
        const Ty *ptr = ty_builtin(m->cx, "RawPointer");
        IrValue *object = slice_binary(&b, "and_Int64", word, tag, irb_int(&b, word, 0x0fffffffffffffffLL));
        IrValue *offset = slice_binary(&b, "lshr_Int64", word, raw, irb_int(&b, word, 16));
        IrValue *bytes = slice_binary(&b, "add_Int64", word, object, irb_int(&b, word, 32));
        IrValue *where = slice_binary(&b, "add_Int64", word, bytes, offset);
        IrValue *p = irb_builtin(&b, "inttoptr_RawPointer", NULL, ptr, &where, 1);
        value = irb_load(&b, irb_cast(&b, IR_POINTER_TO_ADDRESS_OP, p, result->ty), IR_F_TRIVIAL);
    } else {
        /* Discard cached stride and alignment, then mark the new encoding. */
        IrValue *offset = slice_binary(&b, "and_Int64", word, raw, mask);
        IrValue *bits = slice_binary(&b, "add_Int64", word, offset, irb_int(&b, word, 0x10004));
        value = irb_cast(&b, IR_UNCHECKED_BITCAST_OP, bits, arg->ty);
        if (arg->is_addr) irb_store(&b, value, arg, IR_F_ASSIGN);
    }
    irb_br(&b, join, &value, call->result_count);
    return true;
}

bool ir_opt_utf8_slice_indices(IrModule *m, IrFunc *f, Arena *arena) {
    if (f->sig->async || f->sig->coro != IR_CORO_NONE || f->blocks.count > 512) return false;
    /* Spend the extra branches only on calls inside a loop. */
    IrLoopInfo *loops = NULL;
    IrInst *calls[16];
    unsigned count = 0;
    for (uint32_t n = 0; n < f->blocks.count && count < 16; ++n) {
        IrBlock *bb = f->blocks.items[n];
        for (IrInst *i = bb->first; i && count < 16; i = i->next) {
            IrUtf8SliceOp op = ir_opt_utf8_slice_op(i);
            if (!op) continue;
            if (!loops) loops = ir_loop_build(f, NULL, arena);
            if (!loops || !ir_loop_of(loops, bb)) break;
            calls[count++] = i;
        }
    }
    bool changed = false;
    while (count) changed |= lower_slice_index(m, f, arena, calls[--count]);
    if (changed) ir_preds(f);
    return changed;
}

static bool utf8_is_substring_count_callee(const IrValue *cv) {
    if (!cv || !cv->def || cv->def->op != IR_FUNCTION_REF_OP || !cv->def->at.func ||
        !cv->def->at.func->symbol)
        return false;
    const char *sym = cv->def->at.func->symbol;
    return strcmp(sym, "$sSlsE5countSivg") == 0 ||
           strcmp(sym, "$sSs8UTF8ViewV5countSivg") == 0;
}

static bool utf8_sub_addr_clobbered(const IrInst *from, const IrInst *to, const IrValue *ad) {
    for (const IrInst *it = from; it && it != to; it = it->next) {
        if (it->op == IR_STORE_OP && it->operand_count >= 2 && it->operands[1] == ad) return true;
        if (it->op == IR_COPY_ADDR_OP && it->operand_count >= 2 && it->operands[1] == ad) return true;
        if (it->op == IR_DESTROY_ADDR_OP && it->operand_count >= 1 && it->operands[0] == ad) return true;
        if (ir_may_call(it) && it->op != IR_APPLY_OP) return true;
        if (it->op == IR_APPLY_OP) {
            for (uint32_t k = 1; k < it->operand_count; k++) {
                if (it->operands[k] == ad) return true;
            }
        }
    }
    return false;
}

/* Fast-path Substring.utf8.count for native UTF-8 bases with zero transcoded
 * index offset: reads lower/upper String.Index raw bits (+0, +8) and String
 * discriminator (+24), avoiding UTF8View construction, ARC, and generic
 * Collection.count dispatch. Falls back to the original call sequence for
 * bridged foreign strings or transcoded indices. */
static bool lower_substring_utf8_count(IrModule *m, IrFunc *f, Arena *arena) {
    if (!m->cx || !m->cx->options || m->cx->options->optimize != ONE_LEVEL_SPEED) return false;
    if (f->blocks.count + 12u > 512u) return false;
    const Ty *i64_ty = ty_builtin(m->cx, "Int64");
    const Ty *i1_ty = ty_builtin(m->cx, "Int1");
    if (!i64_ty || !i1_ty) return false;

    bool changed = false;
    uint32_t skip_cap = f->block_count + 128u;
    bool *skip_bb = ONE_NEW_N(arena, bool, skip_cap);
    uint32_t rewrites = 0;

    for (uint32_t bi = 0; bi < f->blocks.count && rewrites < 16u; bi++) {
        IrBlock *bb = f->blocks.items[bi];
        if (!bb || (bb->id < skip_cap && skip_bb[bb->id])) continue;
        if (f->blocks.count + 12u > 512u) break;

        for (IrInst *cnt_call = bb->first; cnt_call && rewrites < 16u; cnt_call = cnt_call->next) {
            if ((cnt_call->at.flags & IR_F_IMPLICIT) ||
                cnt_call->op != IR_APPLY_OP || cnt_call->result_count != 1 ||
                cnt_call->operand_count != 2 || !utf8_is_substring_count_callee(cnt_call->operands[0]))
                continue;
            IrValue *view_ad = cnt_call->operands[1];
            IrValue *orig_res = cnt_call->results[0];
            if (!view_ad || !view_ad->is_addr || !utf8_is_swift_substring_utf8view_ty(view_ad->ty))
                continue;
            if (!orig_res || orig_res->is_addr || !is_swift_int_ty(orig_res->ty)) continue;
            if (!view_ad->def || view_ad->def->op != IR_ALLOC_STACK_OP) continue;

            /* Find matching store [init] %view to %view_ad and destroy_addr %view_ad in bb. */
            IrInst *st = NULL, *da = NULL;
            for (IrInst *it = cnt_call->prev; it; it = it->prev) {
                if (it->op == IR_STORE_OP && it->operand_count == 2 && it->operands[1] == view_ad &&
                    (it->at.flags & IR_F_INIT)) {
                    st = it;
                    break;
                }
                if (it->op == IR_APPLY_OP || it->op == IR_BEGIN_APPLY_OP || it->op == IR_TRY_APPLY_OP)
                    break;
                if (it->op == IR_STORE_OP || it->op == IR_COPY_ADDR_OP) break;
            }
            if (!st) continue;
            for (IrInst *it = cnt_call->next; it; it = it->next) {
                if (it->op == IR_DESTROY_ADDR_OP && it->operand_count == 1 && it->operands[0] == view_ad) {
                    da = it;
                    break;
                }
                if (it->op == IR_DEALLOC_STACK_OP && it->operand_count == 1 && it->operands[0] == view_ad)
                    break;
                if (it->op == IR_APPLY_OP || it->op == IR_STORE_OP || it->op == IR_COPY_ADDR_OP)
                    break;
            }
            if (!da || !da->next) continue;
            /* Verify view_ad is not used anywhere else besides alloc/store/cnt_call/da/dealloc. */
            uint32_t expected_uses = 3u;
            bool view_clean = true;
            for (uint32_t b2 = 0; b2 < f->blocks.count && view_clean; b2++) {
                for (const IrInst *u = f->blocks.items[b2]->first; u; u = u->next) {
                    for (uint32_t k = 0; k < u->operand_count; k++) {
                        if (u->operands[k] != view_ad) continue;
                        if (u == st || u == cnt_call || u == da) continue;
                        if (u->op == IR_DEALLOC_STACK_OP && u->operand_count == 1) {
                            expected_uses++;
                            continue;
                        }
                        view_clean = false;
                        break;
                    }
                }
            }
            if (!view_clean || view_ad->uses != expected_uses) continue;

            IrValue *view_v = st->operands[0];
            if (!view_v || !view_v->def || view_v->def->block != bb) continue;
            IrInst *utf8_call = view_v->def;
            if (utf8_call->op != IR_APPLY_OP || utf8_call->operand_count != 2 ||
                utf8_call->result_count != 1 || view_v->uses != 1u ||
                view_v->ty != view_ad->ty ||
                !utf8_is_func_sym(utf8_call->operands[0], "$sSs4utf8Ss8UTF8ViewVvg"))
                continue;
            /* Ensure nothing between utf8_call and da has side effects other than
             * the expected destroy_value(sub_v), store, view_alloc, function_ref,
             * cnt_call, destroy_addr. */
            IrValue *sub_v = utf8_call->operands[1];
            if (!sub_v || !utf8_is_swift_substring_ty(sub_v->ty) || sub_v->is_addr) continue;

            IrInst *sub_load = NULL;
            IrValue *sub_ad = NULL;
            IrInst *sub_destroy = NULL;
            if (sub_v->def && sub_v->def->block == bb &&
                sub_v->def->op == IR_LOAD_OP && sub_v->def->operand_count == 1 &&
                sub_v->def->operands[0] && sub_v->def->operands[0]->is_addr &&
                utf8_is_swift_substring_ty(sub_v->def->operands[0]->ty) &&
                sub_v->def->operands[0]->def &&
                sub_v->def->operands[0]->def->op != IR_GLOBAL_ADDR_OP) {
                sub_load = sub_v->def;
                sub_ad = sub_load->operands[0];
                if (utf8_sub_addr_clobbered(sub_load->next, utf8_call, sub_ad)) continue;
            } else if (sub_v->own != IR_GUARANTEED) {
                continue;
            }
            /* Check instructions strictly inside utf8_call->next .. st. */
            bool mid_ok = true;
            for (IrInst *it = utf8_call->next; it && it != st; it = it->next) {
                if (it->op == IR_DESTROY_VALUE_OP && it->operand_count == 1 &&
                    it->operands[0] == sub_v) {
                    sub_destroy = it;
                    continue;
                }
                if (it->op == IR_ALLOC_STACK_OP || it->op == IR_FUNCTION_REF_OP ||
                    it->op == IR_DEBUG_VALUE_OP)
                    continue;
                mid_ok = false;
                break;
            }
            if (!mid_ok) continue;
            /* Check instructions strictly inside st->next .. cnt_call. */
            for (IrInst *it = st->next; it && it != cnt_call; it = it->next) {
                if (it->op == IR_FUNCTION_REF_OP || it->op == IR_DEBUG_VALUE_OP) continue;
                mid_ok = false;
                break;
            }
            if (!mid_ok) continue;
            /* If sub_v came from a local load [copy] and its only uses are utf8_call
             * and sub_destroy, sink sub_load (and sub_destroy) into slow_bb so the
             * fast path performs zero ARC operations! */
            IrInst *first_moved = utf8_call;
            if (sub_load && sub_destroy && sub_v->uses == 2u) {
                bool gap_ok = true;
                for (IrInst *it = sub_load->next; it && it != utf8_call; it = it->next) {
                    if (it->op != IR_FUNCTION_REF_OP && it->op != IR_DEBUG_VALUE_OP) {
                        gap_ok = false;
                        break;
                    }
                }
                if (gap_ok) first_moved = sub_load;
            }
            /* Also ensure we do not create an ownership mismatch: if sub_destroy is
             * inside slow_bb, sub_load MUST also be moved into slow_bb. */
            if (sub_destroy && first_moved != sub_load) continue;
            /* If view_ad is allocated inside first_moved..st, hoist the alloc_stack
             * just before first_moved (when no other alloc_stack is between them)
             * so view_ad dominates both fast_bb/slow_bb and stays LIFO-balanced
             * with its dealloc_stack in cont_bb. */
            if (view_ad->def->block == bb) {
                bool alloc_in_moved = false;
                bool other_alloc = false;
                for (IrInst *it = first_moved; it && it != da->next; it = it->next) {
                    if (it == view_ad->def) { alloc_in_moved = true; break; }
                    if (it->op == IR_ALLOC_STACK_OP || it->op == IR_DEALLOC_STACK_OP) {
                        other_alloc = true;
                        break;
                    }
                }
                if (other_alloc) continue;
                if (alloc_in_moved) {
                    IrInst *old_va = view_ad->def;
                    IrInst *new_va = ir_insert_before(first_moved, IR_ALLOC_STACK_OP, NULL, 0,
                                                      &old_va->at, NULL, 0);
                    if (!new_va || new_va->result_count != 1) continue;
                    if (view_ad->id < f->value_count) {
                        IrValue **vby = ONE_NEW_N(arena, IrValue *, f->value_count);
                        vby[view_ad->id] = new_va->results[0];
                        ir_replace_uses(f, vby);
                    }
                    ir_remove(old_va);
                    view_ad = new_va->results[0];
                }
            }
            /* Ensure no def inside first_moved..da (except orig_res) escapes past da. */
            bool leak = false;
            for (IrInst *it = first_moved; it && it != da->next && !leak; it = it->next) {
                if (it->op == IR_ALLOC_STACK_OP || it->op == IR_FUNCTION_REF_OP) continue;
                for (uint32_t r = 0; r < it->result_count && !leak; r++) {
                    IrValue *rv = it->results[r];
                    if (rv == orig_res) continue;
                    for (uint32_t b2 = 0; b2 < f->blocks.count && !leak; b2++) {
                        for (const IrInst *u = f->blocks.items[b2]->first; u && !leak; u = u->next) {
                            bool in_rng = false;
                            if (u->block == bb) {
                                for (const IrInst *t = first_moved; t != da->next; t = t->next) {
                                    if (t == u) { in_rng = true; break; }
                                }
                            }
                            if (in_rng) continue;
                            for (uint32_t k = 0; k < u->operand_count; k++) {
                                if (u->operands[k] == rv) { leak = true; break; }
                            }
                        }
                    }
                }
            }
            if (leak) continue;
            /* Ensure sub_ad is not used as a dealloc target inside first_moved..da. */
            if (sub_ad) {
                bool sub_dead = false;
                for (IrInst *it = first_moved; it && it != da->next; it = it->next) {
                    if (it->op == IR_DEALLOC_STACK_OP && it->operand_count == 1 &&
                        it->operands[0] == sub_ad) {
                        sub_dead = true;
                        break;
                    }
                }
                if (sub_dead) continue;
            }
            /* Also ensure cnt_call's function_ref (if in first_moved..cnt_call) stays valid
             * and no alloc_stack is started inside first_moved..da without dealloc inside it. */
            uint32_t moved_allocs = 0;
            for (IrInst *it = first_moved; it && it != da->next; it = it->next) {
                if (it->op == IR_ALLOC_STACK_OP) moved_allocs++;
            }
            if (moved_allocs != 0) continue;

            const Ty *int_ty = orig_res->ty;
            const Ty *sub_ty = sub_v->ty;
            IrB b = {.m = m, .f = f, .block = bb, .loc = cnt_call->loc,
                     .scope = cnt_call->scope, .implicit = true};
            IrBlock *cont_bb = utf8_split_block(&b, bb, da->next);
            IrBlock *slow_bb = utf8_split_block(&b, bb, first_moved);
            IrBlock *fast_bb = irb_block(&b);
            if (slow_bb->id < skip_cap) skip_bb[slow_bb->id] = true;
            utf8_place_after(f, bb, fast_bb);
            utf8_place_after(f, fast_bb, cont_bb);

            IrValue *res_param = irb_param(&b, cont_bb, int_ty, false, IR_NONE);
            if (orig_res->id < f->value_count) {
                IrValue **by = ONE_NEW_N(arena, IrValue *, f->value_count);
                by[orig_res->id] = res_param;
                ir_replace_uses(f, by);
            }
            cnt_call->at.flags |= IR_F_IMPLICIT;
            irb_at(&b, slow_bb);
            irb_br(&b, cont_bb, &orig_res, 1);

            /* bb: read si_raw (+0), ei_raw (+8), base_w1 (+24). */
            irb_at(&b, bb);
            IrValue *tmp_sub = NULL, *sb_tok = NULL, *read_ad = sub_ad;
            if (!read_ad) {
                tmp_sub = irb_inst(&b, IR_ALLOC_STACK_OP, NULL, 0,
                                   &(IrAttrs){.ty = sub_ty}, NULL, 0)->results[0];
                sb_tok = irb_inst(&b, IR_STORE_BORROW_OP, (IrValue *const[]){sub_v, tmp_sub}, 2,
                                  NULL, NULL, 0)->results[0];
                read_ad = tmp_sub;
            }
            IrValue *c8 = irb_int(&b, i64_ty, 8);
            IrValue *c16 = irb_int(&b, i64_ty, 16);
            IrValue *c24 = irb_int(&b, i64_ty, 24);
            IrValue *zero = irb_int(&b, i64_ty, 0);
            IrValue *srp = irb_inst(&b, IR_ADDRESS_TO_POINTER_OP, &read_ad, 1, NULL, NULL, 0)->results[0];
            IrValue *sip = irb_inst(&b, IR_POINTER_TO_ADDRESS_OP, &srp, 1,
                                    &(IrAttrs){.ty = i64_ty}, NULL, 0)->results[0];
            IrValue *si_raw = irb_load(&b, sip, IR_F_TRIVIAL);
            IrValue *ei_rp = irb_inst(&b, IR_INDEX_RAW_POINTER_OP, (IrValue *const[]){srp, c8}, 2,
                                      NULL, NULL, 0)->results[0];
            IrValue *eip = irb_inst(&b, IR_POINTER_TO_ADDRESS_OP, &ei_rp, 1,
                                    &(IrAttrs){.ty = i64_ty}, NULL, 0)->results[0];
            IrValue *ei_raw = irb_load(&b, eip, IR_F_TRIVIAL);
            IrValue *w1_rp = irb_inst(&b, IR_INDEX_RAW_POINTER_OP, (IrValue *const[]){srp, c24}, 2,
                                      NULL, NULL, 0)->results[0];
            IrValue *w1p = irb_inst(&b, IR_POINTER_TO_ADDRESS_OP, &w1_rp, 1,
                                    &(IrAttrs){.ty = i64_ty}, NULL, 0)->results[0];
            IrValue *base_w1 = irb_load(&b, w1p, IR_F_TRIVIAL);
            if (tmp_sub) {
                (void)irb_inst(&b, IR_END_BORROW_OP, &sb_tok, 1, NULL, NULL, 0);
                (void)irb_inst(&b, IR_DEALLOC_STACK_OP, &tmp_sub, 1, NULL, NULL, 0);
            }
            /* Native UTF-8 check: not foreign (!isSmall && isCocoa) and transcodedOffset == 0. */
            IrValue *or_idx = irb_inst(&b, IR_BUILTIN_OP, (IrValue *const[]){si_raw, ei_raw}, 2,
                                       &(IrAttrs){.text = sv_from_cstr("or_Int64")}, &i64_ty, 1)->results[0];
            IrValue *tr_m = irb_int(&b, i64_ty, (int64_t)0xC000);
            IrValue *tr_b = irb_inst(&b, IR_BUILTIN_OP, (IrValue *const[]){or_idx, tr_m}, 2,
                                     &(IrAttrs){.text = sv_from_cstr("and_Int64")}, &i64_ty, 1)->results[0];
            IrValue *tr_ok = irb_inst(&b, IR_BUILTIN_OP, (IrValue *const[]){tr_b, zero}, 2,
                                      &(IrAttrs){.text = sv_from_cstr("cmp_eq_Int64")}, &i1_ty, 1)->results[0];
            IrValue *f_m = irb_int(&b, i64_ty, (int64_t)UINT64_C(0x6000000000000000));
            IrValue *f_e = irb_int(&b, i64_ty, (int64_t)UINT64_C(0x4000000000000000));
            IrValue *f_b = irb_inst(&b, IR_BUILTIN_OP, (IrValue *const[]){base_w1, f_m}, 2,
                                    &(IrAttrs){.text = sv_from_cstr("and_Int64")}, &i64_ty, 1)->results[0];
            IrValue *utf8_ok = irb_inst(&b, IR_BUILTIN_OP, (IrValue *const[]){f_b, f_e}, 2,
                                        &(IrAttrs){.text = sv_from_cstr("cmp_ne_Int64")}, &i1_ty, 1)->results[0];
            IrValue *fast_ok = irb_inst(&b, IR_BUILTIN_OP, (IrValue *const[]){tr_ok, utf8_ok}, 2,
                                        &(IrAttrs){.text = sv_from_cstr("and_Int1")}, &i1_ty, 1)->results[0];
            irb_cond_br(&b, fast_ok, fast_bb, slow_bb);

            irb_at(&b, fast_bb);
            IrValue *lo = irb_inst(&b, IR_BUILTIN_OP, (IrValue *const[]){si_raw, c16}, 2,
                                   &(IrAttrs){.text = sv_from_cstr("lshr_Int64")}, &i64_ty, 1)->results[0];
            IrValue *hi = irb_inst(&b, IR_BUILTIN_OP, (IrValue *const[]){ei_raw, c16}, 2,
                                   &(IrAttrs){.text = sv_from_cstr("lshr_Int64")}, &i64_ty, 1)->results[0];
            IrValue *len_i64 = irb_inst(&b, IR_BUILTIN_OP, (IrValue *const[]){hi, lo}, 2,
                                        &(IrAttrs){.text = sv_from_cstr("sub_Int64")}, &i64_ty, 1)->results[0];
            IrValue *len_int = irb_inst(&b, IR_STRUCT_OP, &len_i64, 1,
                                        &(IrAttrs){.ty = int_ty}, NULL, 0)->results[0];
            irb_br(&b, cont_bb, &len_int, 1);

            changed = true;
            rewrites++;
            break;
        }
    }
    if (changed) ir_preds(f);
    return changed;
}

/* ---- Fast exact UTF-8 byte-scan lowering for String/Substring.split(separator: <ASCII>) ---- */

static bool utf8_is_swift_substring_ty(const Ty *ty) {
    if (!ty || !ty_is(ty, TY_NOMINAL)) return false;
    const Dcl *d = ty_decl(ty);
    return d && d->kind == DCL_STRUCT && d->parent &&
           sv_same_cstr(d->parent->name, "Swift") && sv_same_cstr(d->name, "Substring");
}

static bool utf8_is_substring_array_ty(const Ty *ty) {
    if (!ty || !ty_is(ty, TY_NOMINAL)) return false;
    const Dcl *d = ty_decl(ty);
    return d && d->kind == DCL_STRUCT && d->parent &&
           sv_same_cstr(d->parent->name, "Swift") && sv_same_cstr(d->name, "Array") &&
           ty->as.nominal.arg_count == 1 &&
           utf8_is_swift_substring_ty(ty->as.nominal.args[0]);
}

static bool utf8_match_ascii_char_sep(const IrValue *sep_ad, uint8_t *sep_out) {
    if (!sep_ad || !sep_ad->is_addr || !sep_ad->def || sep_ad->def->op != IR_ALLOC_STACK_OP)
        return false;
    /* Find unique store [init] into sep_ad. */
    const IrFunc *f = sep_ad->def->block ? sep_ad->def->block->func : NULL;
    if (!f) return false;
    const IrInst *st = NULL;
    uint32_t stores = 0;
    const IrBlock *bb = sep_ad->def->block;
    for (const IrInst *it = sep_ad->def->next; it; it = it->next) {
        if (it->op == IR_STORE_OP && it->operand_count == 2 && it->operands[1] == sep_ad) {
            st = it;
            stores++;
        }
    }
    if (!st || stores != 1u) return false;
    (void)bb;
    const IrValue *cv = st->operands[0];
    if (!cv || !cv->def || cv->def->op != IR_APPLY_OP || cv->def->operand_count != 5)
        return false;
    if (!utf8_is_func_sym(cv->def->operands[0],
                          "$sSJ38_builtinExtendedGraphemeClusterLiteral17utf8CodeUnitCount7isASCIISJBp_BwBi1_tcfC"))
        return false;
    uint64_t nbytes = 0;
    if (!get_int_lit(cv->def->operands[2], &nbytes) || nbytes != 1u) return false;
    const IrValue *asc_v = cv->def->operands[3];
    if (!asc_v || !asc_v->def || asc_v->def->op != IR_INTEGER_LITERAL_OP) return false;
    if (!sv_same_cstr(asc_v->def->at.text, "1") && !sv_same_cstr(asc_v->def->at.text, "-1"))
        return false;
    const IrValue *lit = cv->def->operands[1];
    if (!lit || !lit->def || lit->def->op != IR_STRING_LITERAL_OP || !lit->def->at.text.ptr)
        return false;
    uint8_t b = 0;
    if (lit->def->at.text.len == 1u) {
        b = (uint8_t)lit->def->at.text.ptr[0];
    } else if (lit->def->at.text.len == 2u && lit->def->at.text.ptr[0] == '\\') {
        if (lit->def->at.text.ptr[1] == 'n') b = '\n';
        else if (lit->def->at.text.ptr[1] == 't') b = '\t';
        else if (lit->def->at.text.ptr[1] == 'r') b = '\r';
        else return false;
    } else {
        return false;
    }
    if (b != '\n' && b != '\t' && !(b >= 0x20u && b <= 0x7Eu)) return false;
    *sep_out = b;
    return true;
}

static bool utf8_match_bool_const(const IrValue *v, bool *out) {
    if (!v || !v->def) return false;
    if (v->def->op == IR_STRUCT_OP && v->def->operand_count == 1) {
        const IrValue *iv = v->def->operands[0];
        if (!iv || !iv->def || iv->def->op != IR_INTEGER_LITERAL_OP) return false;
        if (sv_same_cstr(iv->def->at.text, "0")) { *out = false; return true; }
        if (sv_same_cstr(iv->def->at.text, "1") || sv_same_cstr(iv->def->at.text, "-1")) {
            *out = true;
            return true;
        }
        return false;
    }
    if (v->def->op == IR_APPLY_OP && v->def->operand_count == 3 &&
        utf8_is_func_sym(v->def->operands[0], "$sSb22_builtinBooleanLiteralABBp_tcfC")) {
        const IrValue *iv = v->def->operands[1];
        if (!iv || !iv->def || iv->def->op != IR_INTEGER_LITERAL_OP) return false;
        if (sv_same_cstr(iv->def->at.text, "0")) { *out = false; return true; }
        if (sv_same_cstr(iv->def->at.text, "1") || sv_same_cstr(iv->def->at.text, "-1")) {
            *out = true;
            return true;
        }
        return false;
    }
    return false;
}

static void utf8_emit_write_substring(IrB *b, IrValue *out_rp, IrValue *out_idx,
                                      IrValue *tok_s, IrValue *tok_e,
                                      IrValue *str_ad, const Ty *str_ty,
                                      const Ty *i64_ty) {
    IrValue *c32 = irb_int(b, i64_ty, 32);
    IrValue *c16 = irb_int(b, i64_ty, 16);
    IrValue *c8 = irb_int(b, i64_ty, 8);
    IrValue *c7 = irb_int(b, i64_ty, 7);

    IrValue *byte_off = irb_inst(b, IR_BUILTIN_OP, (IrValue *const[]){out_idx, c32}, 2,
                                 &(IrAttrs){.text = sv_from_cstr("mul_Int64")}, &i64_ty, 1)->results[0];
    IrValue *elem_rp = irb_inst(b, IR_INDEX_RAW_POINTER_OP, (IrValue *const[]){out_rp, byte_off}, 2,
                                NULL, NULL, 0)->results[0];
    IrValue *s_sh = irb_inst(b, IR_BUILTIN_OP, (IrValue *const[]){tok_s, c16}, 2,
                             &(IrAttrs){.text = sv_from_cstr("shl_Int64")}, &i64_ty, 1)->results[0];
    IrValue *s_idx = irb_inst(b, IR_BUILTIN_OP, (IrValue *const[]){s_sh, c7}, 2,
                              &(IrAttrs){.text = sv_from_cstr("or_Int64")}, &i64_ty, 1)->results[0];
    IrValue *e_sh = irb_inst(b, IR_BUILTIN_OP, (IrValue *const[]){tok_e, c16}, 2,
                             &(IrAttrs){.text = sv_from_cstr("shl_Int64")}, &i64_ty, 1)->results[0];
    IrValue *e_idx = irb_inst(b, IR_BUILTIN_OP, (IrValue *const[]){e_sh, c7}, 2,
                              &(IrAttrs){.text = sv_from_cstr("or_Int64")}, &i64_ty, 1)->results[0];

    IrValue *p0 = irb_inst(b, IR_POINTER_TO_ADDRESS_OP, &elem_rp, 1,
                           &(IrAttrs){.ty = i64_ty}, NULL, 0)->results[0];
    irb_store(b, s_idx, p0, IR_F_TRIVIAL);
    IrValue *rp1 = irb_inst(b, IR_INDEX_RAW_POINTER_OP, (IrValue *const[]){elem_rp, c8}, 2,
                            NULL, NULL, 0)->results[0];
    IrValue *p1 = irb_inst(b, IR_POINTER_TO_ADDRESS_OP, &rp1, 1,
                           &(IrAttrs){.ty = i64_ty}, NULL, 0)->results[0];
    irb_store(b, e_idx, p1, IR_F_TRIVIAL);

    IrValue *str_copy = irb_load(b, str_ad, IR_F_COPY);
    IrValue *rp2 = irb_inst(b, IR_INDEX_RAW_POINTER_OP, (IrValue *const[]){elem_rp, c16}, 2,
                            NULL, NULL, 0)->results[0];
    IrValue *p2 = irb_inst(b, IR_POINTER_TO_ADDRESS_OP, &rp2, 1,
                           &(IrAttrs){.ty = str_ty}, NULL, 0)->results[0];
    irb_store(b, str_copy, p2, IR_F_INIT);
}

bool ir_opt_utf8_split(IrModule *m, IrFunc *f, Arena *arena) {
    if (!m->cx || !m->cx->options || m->cx->options->optimize != ONE_LEVEL_SPEED) return false;
    if (f->blocks.count + 24u > 512u) return false;
    const Ty *i64_ty = ty_builtin(m->cx, "Int64");
    const Ty *i8_ty = ty_builtin(m->cx, "Int8");
    const Ty *i1_ty = ty_builtin(m->cx, "Int1");
    const Ty *rp_ty = ty_builtin(m->cx, "RawPointer");
    if (!i64_ty || !i8_ty || !i1_ty || !rp_ty) return false;

    IrFunc *alloc_arr_fn = ir_find_func(m, "$ss27_allocateUninitializedArrayySayxG_BptBwlF");
    if (!alloc_arr_fn || !alloc_arr_fn->sig || !alloc_arr_fn->sig->generics ||
        alloc_arr_fn->sig->param_count != 1)
        return false;
    const Ty *word_ty = alloc_arr_fn->sig->params[0].ty;
    if (!word_ty) return false;

    static const char *const k_split_sym =
        "$sSlsSQ7ElementRpzrlE5split9separator9maxSplits25omittingEmptySubsequencesSay11SubSequenceQzGAB_SiSbtF";
    static const char *const k_def_max_sym =
        "$sSlsSQ7ElementRpzrlE5split9separator9maxSplits25omittingEmptySubsequencesSay11SubSequenceQzGAB_SiSbtFfA0_";

    bool changed = false;
    uint32_t rewrites = 0;
    uint32_t skip_cap = f->block_count + 160u;
    bool *skip_bb = ONE_NEW_N(arena, bool, skip_cap);

    for (uint32_t bi = 0; bi < f->blocks.count && rewrites < 8u; bi++) {
        IrBlock *bb = f->blocks.items[bi];
        if (!bb || (bb->id < skip_cap && skip_bb[bb->id])) continue;
        for (IrInst *call = bb->first; call && rewrites < 8u; ) {
            if ((call->at.flags & IR_F_IMPLICIT) || call->op != IR_APPLY_OP ||
                call->operand_count != 5 || call->result_count != 1 ||
                ir_own_operands(call) != 5 || !call->next) {
                call = call->next;
                continue;
            }
            if (!utf8_is_func_sym(call->operands[0], k_split_sym)) {
                call = call->next;
                continue;
            }
            if (f->blocks.count + 24u > 512u) break;

            IrValue *sep_ad = call->operands[1];
            IrValue *max_v = call->operands[2];
            IrValue *omit_v = call->operands[3];
            IrValue *src_ad = call->operands[4];
            IrValue *orig_res = call->results[0];

            if (!src_ad || !src_ad->is_addr) { call = call->next; continue; }
            bool is_str = utf8_is_swift_string_ty(src_ad->ty);
            bool is_sub = utf8_is_swift_substring_ty(src_ad->ty);
            if (!is_str && !is_sub) { call = call->next; continue; }
            if (!utf8_is_substring_array_ty(orig_res->ty)) { call = call->next; continue; }

            uint8_t sep_byte = 0;
            if (!utf8_match_ascii_char_sep(sep_ad, &sep_byte)) { call = call->next; continue; }
            if (!max_v || !max_v->def || max_v->def->op != IR_APPLY_OP ||
                !utf8_is_func_sym(max_v->def->operands[0], k_def_max_sym)) {
                call = call->next;
                continue;
            }
            bool omit_empty = true;
            if (!utf8_match_bool_const(omit_v, &omit_empty)) { call = call->next; continue; }

            const Ty *sub_ty = orig_res->ty->as.nominal.args[0];
            const Ty *str_ty = is_str ? src_ad->ty : NULL;
            if (is_sub) {
                /* Resolve Swift.String type from module declarations/existing funcs. */
                for (uint32_t fi = 0; fi < m->funcs.count && !str_ty; fi++) {
                    const IrFunc *fn2 = m->funcs.items[fi];
                    if (!fn2->sig) continue;
                    for (uint32_t r = 0; r < fn2->sig->result_count && !str_ty; r++) {
                        if (utf8_is_swift_string_ty(fn2->sig->results[r].ty))
                            str_ty = fn2->sig->results[r].ty;
                    }
                    for (uint32_t p = 0; p < fn2->sig->param_count && !str_ty; p++) {
                        if (utf8_is_swift_string_ty(fn2->sig->params[p].ty))
                            str_ty = fn2->sig->params[p].ty;
                    }
                }
            }
            if (!str_ty) { call = call->next; continue; }

            const Substs *alloc_sub = ty_substs(m->cx, alloc_arr_fn->sig->generics, &sub_ty, f->generics);
            if (!alloc_sub) { call = call->next; continue; }

            IrB b = {.m = m, .f = f, .block = bb, .loc = call->loc,
                     .scope = call->scope, .implicit = true};
            IrBlock *cont_bb = utf8_split_block(&b, bb, call->next);
            IrBlock *sm_bb = irb_block(&b);
            IrBlock *lg_chk = irb_block(&b);
            IrBlock *lg_bb = irb_block(&b);
            IrBlock *p1_enter = irb_block(&b);
            IrBlock *p1_hdr = irb_block(&b);
            IrBlock *p1_body = irb_block(&b);
            IrBlock *p1_sep = irb_block(&b);
            IrBlock *p1_sep_ok = irb_block(&b);
            IrBlock *p1_next = irb_block(&b);
            IrBlock *p1_tail = irb_block(&b);
            IrBlock *alloc_bb = irb_block(&b);
            IrBlock *p2_hdr = irb_block(&b);
            IrBlock *p2_body = irb_block(&b);
            IrBlock *p2_sep = irb_block(&b);
            IrBlock *p2_emit = irb_block(&b);
            IrBlock *p2_tail = irb_block(&b);
            IrBlock *p2_emit_t = irb_block(&b);
            IrBlock *fast_done = irb_block(&b);
            IrBlock *slow_bb = irb_block(&b);
            if (slow_bb->id < skip_cap) skip_bb[slow_bb->id] = true;

            utf8_place_after(f, bb, sm_bb);
            utf8_place_after(f, sm_bb, lg_chk);
            utf8_place_after(f, lg_chk, lg_bb);
            utf8_place_after(f, lg_bb, p1_enter);
            utf8_place_after(f, p1_enter, p1_hdr);
            utf8_place_after(f, p1_hdr, p1_body);
            utf8_place_after(f, p1_body, p1_sep);
            utf8_place_after(f, p1_sep, p1_sep_ok);
            utf8_place_after(f, p1_sep_ok, p1_next);
            utf8_place_after(f, p1_next, p1_tail);
            utf8_place_after(f, p1_tail, alloc_bb);
            utf8_place_after(f, alloc_bb, p2_hdr);
            utf8_place_after(f, p2_hdr, p2_body);
            utf8_place_after(f, p2_body, p2_sep);
            utf8_place_after(f, p2_sep, p2_emit);
            utf8_place_after(f, p2_emit, p2_tail);
            utf8_place_after(f, p2_tail, p2_emit_t);
            utf8_place_after(f, p2_emit_t, fast_done);
            utf8_place_after(f, fast_done, cont_bb);

            IrValue *cont_p = irb_param(&b, cont_bb, orig_res->ty, false, IR_OWNED);
            utf8_replace_one(f, arena, orig_res, cont_p);
            IrValue *orig_callee = call->operands[0];
            IrAttrs orig_at = call->at;
            ir_remove(call);

            /* Decode String or Substring header in bb. */
            irb_at(&b, bb);
            IrValue *zero = irb_int(&b, i64_ty, 0);
            IrValue *one = irb_int(&b, i64_ty, 1);
            IrValue *c8 = irb_int(&b, i64_ty, 8);
            IrValue *c16 = irb_int(&b, i64_ty, 16);
            IrValue *c32 = irb_int(&b, i64_ty, 32);
            IrValue *c56 = irb_int(&b, i64_ty, 56);
            IrValue *c15 = irb_int(&b, i64_ty, 15);
            IrValue *sep_v = irb_int(&b, i8_ty, (int64_t)(int8_t)sep_byte);

            IrValue *srp = irb_inst(&b, IR_ADDRESS_TO_POINTER_OP, &src_ad, 1, NULL, NULL, 0)->results[0];
            IrValue *str_rp = srp;
            IrValue *sub_s = zero, *sub_e = zero, *sub_ok = NULL;
            if (is_sub) {
                IrValue *sip = irb_inst(&b, IR_POINTER_TO_ADDRESS_OP, &srp, 1,
                                        &(IrAttrs){.ty = i64_ty}, NULL, 0)->results[0];
                IrValue *si_raw = irb_load(&b, sip, IR_F_TRIVIAL);
                IrValue *ei_rp = irb_inst(&b, IR_INDEX_RAW_POINTER_OP, (IrValue *const[]){srp, c8}, 2,
                                          NULL, NULL, 0)->results[0];
                IrValue *eip = irb_inst(&b, IR_POINTER_TO_ADDRESS_OP, &ei_rp, 1,
                                        &(IrAttrs){.ty = i64_ty}, NULL, 0)->results[0];
                IrValue *ei_raw = irb_load(&b, eip, IR_F_TRIVIAL);
                IrValue *or_idx = irb_inst(&b, IR_BUILTIN_OP, (IrValue *const[]){si_raw, ei_raw}, 2,
                                           &(IrAttrs){.text = sv_from_cstr("or_Int64")}, &i64_ty, 1)->results[0];
                IrValue *tr_m = irb_int(&b, i64_ty, (int64_t)0xC000);
                IrValue *tr_b = irb_inst(&b, IR_BUILTIN_OP, (IrValue *const[]){or_idx, tr_m}, 2,
                                         &(IrAttrs){.text = sv_from_cstr("and_Int64")}, &i64_ty, 1)->results[0];
                sub_ok = irb_inst(&b, IR_BUILTIN_OP, (IrValue *const[]){tr_b, zero}, 2,
                                  &(IrAttrs){.text = sv_from_cstr("cmp_eq_Int64")}, &i1_ty, 1)->results[0];
                sub_s = irb_inst(&b, IR_BUILTIN_OP, (IrValue *const[]){si_raw, c16}, 2,
                                 &(IrAttrs){.text = sv_from_cstr("lshr_Int64")}, &i64_ty, 1)->results[0];
                sub_e = irb_inst(&b, IR_BUILTIN_OP, (IrValue *const[]){ei_raw, c16}, 2,
                                 &(IrAttrs){.text = sv_from_cstr("lshr_Int64")}, &i64_ty, 1)->results[0];
                str_rp = irb_inst(&b, IR_INDEX_RAW_POINTER_OP, (IrValue *const[]){srp, c16}, 2,
                                  NULL, NULL, 0)->results[0];
            }
            IrValue *str_ad = irb_inst(&b, IR_POINTER_TO_ADDRESS_OP, &str_rp, 1,
                                       &(IrAttrs){.ty = str_ty}, NULL, 0)->results[0];
            IrValue *w0p = irb_inst(&b, IR_POINTER_TO_ADDRESS_OP, &str_rp, 1,
                                    &(IrAttrs){.ty = i64_ty}, NULL, 0)->results[0];
            IrValue *w0 = irb_load(&b, w0p, IR_F_TRIVIAL);
            IrValue *w1_rp = irb_inst(&b, IR_INDEX_RAW_POINTER_OP, (IrValue *const[]){str_rp, c8}, 2,
                                      NULL, NULL, 0)->results[0];
            IrValue *w1p = irb_inst(&b, IR_POINTER_TO_ADDRESS_OP, &w1_rp, 1,
                                    &(IrAttrs){.ty = i64_ty}, NULL, 0)->results[0];
            IrValue *w1 = irb_load(&b, w1p, IR_F_TRIVIAL);

            IrValue *sm_m = irb_int(&b, i64_ty, (int64_t)UINT64_C(0x2000000000000000));
            IrValue *sm_b = irb_inst(&b, IR_BUILTIN_OP, (IrValue *const[]){w1, sm_m}, 2,
                                     &(IrAttrs){.text = sv_from_cstr("and_Int64")}, &i64_ty, 1)->results[0];
            IrValue *is_sm = irb_inst(&b, IR_BUILTIN_OP, (IrValue *const[]){sm_b, zero}, 2,
                                      &(IrAttrs){.text = sv_from_cstr("cmp_ne_Int64")}, &i1_ty, 1)->results[0];
            irb_cond_br(&b, is_sm, sm_bb, lg_chk);

            irb_at(&b, sm_bb);
            IrValue *sm_sh = irb_inst(&b, IR_BUILTIN_OP, (IrValue *const[]){w1, c56}, 2,
                                      &(IrAttrs){.text = sv_from_cstr("lshr_Int64")}, &i64_ty, 1)->results[0];
            IrValue *sm_len = irb_inst(&b, IR_BUILTIN_OP, (IrValue *const[]){sm_sh, c15}, 2,
                                       &(IrAttrs){.text = sv_from_cstr("and_Int64")}, &i64_ty, 1)->results[0];
            irb_br(&b, p1_enter, (IrValue *const[]){str_rp, sm_len}, 2);

            irb_at(&b, lg_chk);
            IrValue *fl_m = irb_int(&b, i64_ty, (int64_t)UINT64_C(0x7000000000000000));
            IrValue *fl_b = irb_inst(&b, IR_BUILTIN_OP, (IrValue *const[]){w1, fl_m}, 2,
                                     &(IrAttrs){.text = sv_from_cstr("and_Int64")}, &i64_ty, 1)->results[0];
            IrValue *fl_ok = irb_inst(&b, IR_BUILTIN_OP, (IrValue *const[]){fl_b, zero}, 2,
                                      &(IrAttrs){.text = sv_from_cstr("cmp_eq_Int64")}, &i1_ty, 1)->results[0];
            IrValue *cg_m = irb_int(&b, i64_ty, (int64_t)UINT64_C(0x1000000000000000));
            IrValue *cg_b = irb_inst(&b, IR_BUILTIN_OP, (IrValue *const[]){w0, cg_m}, 2,
                                     &(IrAttrs){.text = sv_from_cstr("and_Int64")}, &i64_ty, 1)->results[0];
            IrValue *cg_ok = irb_inst(&b, IR_BUILTIN_OP, (IrValue *const[]){cg_b, zero}, 2,
                                      &(IrAttrs){.text = sv_from_cstr("cmp_ne_Int64")}, &i1_ty, 1)->results[0];
            IrValue *nat_ok = irb_inst(&b, IR_BUILTIN_OP, (IrValue *const[]){fl_ok, cg_ok}, 2,
                                       &(IrAttrs){.text = sv_from_cstr("and_Int1")}, &i1_ty, 1)->results[0];
            irb_cond_br(&b, nat_ok, lg_bb, slow_bb);

            irb_at(&b, lg_bb);
            IrValue *len_m = irb_int(&b, i64_ty, (int64_t)UINT64_C(0x0000FFFFFFFFFFFF));
            IrValue *lg_len = irb_inst(&b, IR_BUILTIN_OP, (IrValue *const[]){w0, len_m}, 2,
                                       &(IrAttrs){.text = sv_from_cstr("and_Int64")}, &i64_ty, 1)->results[0];
            IrValue *pt_m = irb_int(&b, i64_ty, (int64_t)UINT64_C(0x00FFFFFFFFFFFFFF));
            IrValue *pt_i = irb_inst(&b, IR_BUILTIN_OP, (IrValue *const[]){w1, pt_m}, 2,
                                     &(IrAttrs){.text = sv_from_cstr("and_Int64")}, &i64_ty, 1)->results[0];
            IrValue *pt_p = irb_inst(&b, IR_BUILTIN_OP, &pt_i, 1,
                                     &(IrAttrs){.text = sv_from_cstr("inttoptr_RawPointer")},
                                     &rp_ty, 1)->results[0];
            IrValue *lg_base = irb_inst(&b, IR_INDEX_RAW_POINTER_OP, (IrValue *const[]){pt_p, c32}, 2,
                                        NULL, NULL, 0)->results[0];
            irb_br(&b, p1_enter, (IrValue *const[]){lg_base, lg_len}, 2);

            IrValue *base_rp = irb_param(&b, p1_enter, rp_ty, false, IR_NONE);
            IrValue *str_len = irb_param(&b, p1_enter, i64_ty, false, IR_NONE);
            irb_at(&b, p1_enter);
            IrValue *start_off = is_sub ? sub_s : zero;
            IrValue *end_off = is_sub ? sub_e : str_len;
            if (is_sub) {
                IrValue *se_ok = irb_inst(&b, IR_BUILTIN_OP, (IrValue *const[]){sub_s, sub_e}, 2,
                                          &(IrAttrs){.text = sv_from_cstr("cmp_ule_Int64")}, &i1_ty, 1)->results[0];
                IrValue *el_ok = irb_inst(&b, IR_BUILTIN_OP, (IrValue *const[]){sub_e, str_len}, 2,
                                          &(IrAttrs){.text = sv_from_cstr("cmp_ule_Int64")}, &i1_ty, 1)->results[0];
                IrValue *ok1 = irb_inst(&b, IR_BUILTIN_OP, (IrValue *const[]){sub_ok, se_ok}, 2,
                                        &(IrAttrs){.text = sv_from_cstr("and_Int1")}, &i1_ty, 1)->results[0];
                IrValue *ok2 = irb_inst(&b, IR_BUILTIN_OP, (IrValue *const[]){ok1, el_ok}, 2,
                                        &(IrAttrs){.text = sv_from_cstr("and_Int1")}, &i1_ty, 1)->results[0];
                IrBlock *p1_go = irb_block(&b);
                utf8_place_after(f, p1_enter, p1_go);
                irb_cond_br(&b, ok2, p1_go, slow_bb);
                irb_at(&b, p1_go);
            }
            irb_br(&b, p1_hdr, (IrValue *const[]){start_off, zero, start_off, irb_int(&b, i8_ty, 0)}, 4);

            /* Pass 1: count slices and verify exact UAX #29 break safety. */
            IrValue *p1_i = irb_param(&b, p1_hdr, i64_ty, false, IR_NONE);
            IrValue *p1_cnt = irb_param(&b, p1_hdr, i64_ty, false, IR_NONE);
            IrValue *p1_ts = irb_param(&b, p1_hdr, i64_ty, false, IR_NONE);
            IrValue *p1_prev = irb_param(&b, p1_hdr, i8_ty, false, IR_NONE);
            irb_at(&b, p1_hdr);
            IrValue *p1_more = irb_inst(&b, IR_BUILTIN_OP, (IrValue *const[]){p1_i, end_off}, 2,
                                        &(IrAttrs){.text = sv_from_cstr("cmp_slt_Int64")}, &i1_ty, 1)->results[0];
            irb_cond_br(&b, p1_more, p1_body, p1_tail);

            irb_at(&b, p1_body);
            IrValue *b_rp = irb_inst(&b, IR_INDEX_RAW_POINTER_OP, (IrValue *const[]){base_rp, p1_i}, 2,
                                     NULL, NULL, 0)->results[0];
            IrValue *b_ad = irb_inst(&b, IR_POINTER_TO_ADDRESS_OP, &b_rp, 1,
                                     &(IrAttrs){.ty = i8_ty}, NULL, 0)->results[0];
            IrValue *bv = irb_load(&b, b_ad, IR_F_TRIVIAL);
            IrValue *is_sep = irb_inst(&b, IR_BUILTIN_OP, (IrValue *const[]){bv, sep_v}, 2,
                                       &(IrAttrs){.text = sv_from_cstr("cmp_eq_Int8")}, &i1_ty, 1)->results[0];
            irb_cond_br(&b, is_sep, p1_sep, p1_next);

            irb_at(&b, p1_sep);
            IrValue *ni1 = irb_inst(&b, IR_BUILTIN_OP, (IrValue *const[]){p1_i, one}, 2,
                                    &(IrAttrs){.text = sv_from_cstr("add_Int64")}, &i64_ty, 1)->results[0];
            if (sep_byte == '\n') {
                IrValue *cr_v = irb_int(&b, i8_ty, 13);
                IrValue *at_start = irb_inst(&b, IR_BUILTIN_OP, (IrValue *const[]){p1_i, start_off}, 2,
                                             &(IrAttrs){.text = sv_from_cstr("cmp_eq_Int64")}, &i1_ty, 1)->results[0];
                IrValue *not_cr = irb_inst(&b, IR_BUILTIN_OP, (IrValue *const[]){p1_prev, cr_v}, 2,
                                           &(IrAttrs){.text = sv_from_cstr("cmp_ne_Int8")}, &i1_ty, 1)->results[0];
                IrValue *lf_safe = irb_inst(&b, IR_BUILTIN_OP, (IrValue *const[]){at_start, not_cr}, 2,
                                            &(IrAttrs){.text = sv_from_cstr("or_Int1")}, &i1_ty, 1)->results[0];
                irb_cond_br(&b, lf_safe, p1_sep_ok, slow_bb);
            } else {
                IrValue *at_end = irb_inst(&b, IR_BUILTIN_OP, (IrValue *const[]){ni1, end_off}, 2,
                                           &(IrAttrs){.text = sv_from_cstr("cmp_sge_Int64")}, &i1_ty, 1)->results[0];
                IrBlock *nb_chk = irb_block(&b);
                utf8_place_after(f, p1_sep, nb_chk);
                irb_cond_br(&b, at_end, p1_sep_ok, nb_chk);

                irb_at(&b, nb_chk);
                IrValue *nb_rp = irb_inst(&b, IR_INDEX_RAW_POINTER_OP, (IrValue *const[]){base_rp, ni1}, 2,
                                          NULL, NULL, 0)->results[0];
                IrValue *nb_ad = irb_inst(&b, IR_POINTER_TO_ADDRESS_OP, &nb_rp, 1,
                                          &(IrAttrs){.ty = i8_ty}, NULL, 0)->results[0];
                IrValue *nb = irb_load(&b, nb_ad, IR_F_TRIVIAL);
                IrValue *nb64 = irb_inst(&b, IR_BUILTIN_OP, &nb, 1,
                                         &(IrAttrs){.text = sv_from_cstr("zext_Int8_Int64")}, &i64_ty, 1)->results[0];
                IrValue *ok_asc = irb_inst(&b, IR_BUILTIN_OP, (IrValue *const[]){nb64, irb_int(&b, i64_ty, 128)}, 2,
                                           &(IrAttrs){.text = sv_from_cstr("cmp_ult_Int64")}, &i1_ty, 1)->results[0];
                IrValue *d_c2 = irb_inst(&b, IR_BUILTIN_OP, (IrValue *const[]){nb64, irb_int(&b, i64_ty, 0xC2)}, 2,
                                         &(IrAttrs){.text = sv_from_cstr("sub_Int64")}, &i64_ty, 1)->results[0];
                IrValue *ok_l1 = irb_inst(&b, IR_BUILTIN_OP, (IrValue *const[]){d_c2, irb_int(&b, i64_ty, 9)}, 2,
                                          &(IrAttrs){.text = sv_from_cstr("cmp_ule_Int64")}, &i1_ty, 1)->results[0];
                IrValue *d_ce = irb_inst(&b, IR_BUILTIN_OP, (IrValue *const[]){nb64, irb_int(&b, i64_ty, 0xCE)}, 2,
                                         &(IrAttrs){.text = sv_from_cstr("sub_Int64")}, &i64_ty, 1)->results[0];
                IrValue *ok_gr = irb_inst(&b, IR_BUILTIN_OP, (IrValue *const[]){d_ce, irb_int(&b, i64_ty, 5)}, 2,
                                          &(IrAttrs){.text = sv_from_cstr("cmp_ule_Int64")}, &i1_ty, 1)->results[0];
                IrValue *d_e4 = irb_inst(&b, IR_BUILTIN_OP, (IrValue *const[]){nb64, irb_int(&b, i64_ty, 0xE4)}, 2,
                                         &(IrAttrs){.text = sv_from_cstr("sub_Int64")}, &i64_ty, 1)->results[0];
                IrValue *ok_cj = irb_inst(&b, IR_BUILTIN_OP, (IrValue *const[]){d_e4, irb_int(&b, i64_ty, 8)}, 2,
                                          &(IrAttrs){.text = sv_from_cstr("cmp_ule_Int64")}, &i1_ty, 1)->results[0];
                IrValue *s1 = irb_inst(&b, IR_BUILTIN_OP, (IrValue *const[]){ok_asc, ok_l1}, 2,
                                       &(IrAttrs){.text = sv_from_cstr("or_Int1")}, &i1_ty, 1)->results[0];
                IrValue *s2 = irb_inst(&b, IR_BUILTIN_OP, (IrValue *const[]){ok_gr, ok_cj}, 2,
                                       &(IrAttrs){.text = sv_from_cstr("or_Int1")}, &i1_ty, 1)->results[0];
                IrValue *s_fast = irb_inst(&b, IR_BUILTIN_OP, (IrValue *const[]){s1, s2}, 2,
                                           &(IrAttrs){.text = sv_from_cstr("or_Int1")}, &i1_ty, 1)->results[0];
                IrBlock *f0_chk = irb_block(&b);
                utf8_place_after(f, nb_chk, f0_chk);
                irb_cond_br(&b, s_fast, p1_sep_ok, f0_chk);

                irb_at(&b, f0_chk);
                IrValue *is_f0 = irb_inst(&b, IR_BUILTIN_OP, (IrValue *const[]){nb64, irb_int(&b, i64_ty, 0xF0)}, 2,
                                          &(IrAttrs){.text = sv_from_cstr("cmp_eq_Int64")}, &i1_ty, 1)->results[0];
                IrValue *ni3 = irb_inst(&b, IR_BUILTIN_OP, (IrValue *const[]){p1_i, irb_int(&b, i64_ty, 3)}, 2,
                                        &(IrAttrs){.text = sv_from_cstr("add_Int64")}, &i64_ty, 1)->results[0];
                IrValue *has3 = irb_inst(&b, IR_BUILTIN_OP, (IrValue *const[]){ni3, end_off}, 2,
                                         &(IrAttrs){.text = sv_from_cstr("cmp_slt_Int64")}, &i1_ty, 1)->results[0];
                IrValue *f0_go = irb_inst(&b, IR_BUILTIN_OP, (IrValue *const[]){is_f0, has3}, 2,
                                          &(IrAttrs){.text = sv_from_cstr("and_Int1")}, &i1_ty, 1)->results[0];
                IrBlock *f0_b = irb_block(&b);
                utf8_place_after(f, f0_chk, f0_b);
                irb_cond_br(&b, f0_go, f0_b, slow_bb);

                irb_at(&b, f0_b);
                IrValue *ni2 = irb_inst(&b, IR_BUILTIN_OP, (IrValue *const[]){p1_i, irb_int(&b, i64_ty, 2)}, 2,
                                        &(IrAttrs){.text = sv_from_cstr("add_Int64")}, &i64_ty, 1)->results[0];
                IrValue *b1_rp = irb_inst(&b, IR_INDEX_RAW_POINTER_OP, (IrValue *const[]){base_rp, ni2}, 2,
                                          NULL, NULL, 0)->results[0];
                IrValue *b1 = irb_load(&b, irb_inst(&b, IR_POINTER_TO_ADDRESS_OP, &b1_rp, 1,
                                                    &(IrAttrs){.ty = i8_ty}, NULL, 0)->results[0], IR_F_TRIVIAL);
                IrValue *b1_64 = irb_inst(&b, IR_BUILTIN_OP, &b1, 1,
                                          &(IrAttrs){.text = sv_from_cstr("zext_Int8_Int64")}, &i64_ty, 1)->results[0];
                IrValue *b2_rp = irb_inst(&b, IR_INDEX_RAW_POINTER_OP, (IrValue *const[]){base_rp, ni3}, 2,
                                          NULL, NULL, 0)->results[0];
                IrValue *b2 = irb_load(&b, irb_inst(&b, IR_POINTER_TO_ADDRESS_OP, &b2_rp, 1,
                                                    &(IrAttrs){.ty = i8_ty}, NULL, 0)->results[0], IR_F_TRIVIAL);
                IrValue *b2_64 = irb_inst(&b, IR_BUILTIN_OP, &b2, 1,
                                          &(IrAttrs){.text = sv_from_cstr("zext_Int8_Int64")}, &i64_ty, 1)->results[0];
                IrValue *b1_ok = irb_inst(&b, IR_BUILTIN_OP, (IrValue *const[]){b1_64, irb_int(&b, i64_ty, 0x9F)}, 2,
                                          &(IrAttrs){.text = sv_from_cstr("cmp_eq_Int64")}, &i1_ty, 1)->results[0];
                IrValue *b2_ne8f = irb_inst(&b, IR_BUILTIN_OP, (IrValue *const[]){b2_64, irb_int(&b, i64_ty, 0x8F)}, 2,
                                            &(IrAttrs){.text = sv_from_cstr("cmp_ne_Int64")}, &i1_ty, 1)->results[0];
                IrValue *b2_nea6 = irb_inst(&b, IR_BUILTIN_OP, (IrValue *const[]){b2_64, irb_int(&b, i64_ty, 0xA6)}, 2,
                                            &(IrAttrs){.text = sv_from_cstr("cmp_ne_Int64")}, &i1_ty, 1)->results[0];
                IrValue *b2_hi = irb_inst(&b, IR_BUILTIN_OP, (IrValue *const[]){b2_64, irb_int(&b, i64_ty, 0xA7)}, 2,
                                          &(IrAttrs){.text = sv_from_cstr("cmp_ule_Int64")}, &i1_ty, 1)->results[0];
                IrValue *b2_lo = irb_inst(&b, IR_BUILTIN_OP, (IrValue *const[]){b2_64, irb_int(&b, i64_ty, 0x80)}, 2,
                                          &(IrAttrs){.text = sv_from_cstr("cmp_uge_Int64")}, &i1_ty, 1)->results[0];
                IrValue *b2_t1 = irb_inst(&b, IR_BUILTIN_OP, (IrValue *const[]){b2_ne8f, b2_nea6}, 2,
                                          &(IrAttrs){.text = sv_from_cstr("and_Int1")}, &i1_ty, 1)->results[0];
                IrValue *b2_t2 = irb_inst(&b, IR_BUILTIN_OP, (IrValue *const[]){b2_lo, b2_hi}, 2,
                                          &(IrAttrs){.text = sv_from_cstr("and_Int1")}, &i1_ty, 1)->results[0];
                IrValue *b2_ok = irb_inst(&b, IR_BUILTIN_OP, (IrValue *const[]){b2_t1, b2_t2}, 2,
                                          &(IrAttrs){.text = sv_from_cstr("and_Int1")}, &i1_ty, 1)->results[0];
                IrValue *em_ok = irb_inst(&b, IR_BUILTIN_OP, (IrValue *const[]){b1_ok, b2_ok}, 2,
                                          &(IrAttrs){.text = sv_from_cstr("and_Int1")}, &i1_ty, 1)->results[0];
                irb_cond_br(&b, em_ok, p1_sep_ok, slow_bb);
            }

            irb_at(&b, p1_sep_ok);
            IrValue *ncnt = irb_inst(&b, IR_BUILTIN_OP, (IrValue *const[]){p1_cnt, one}, 2,
                                     &(IrAttrs){.text = sv_from_cstr("add_Int64")}, &i64_ty, 1)->results[0];
            if (omit_empty) {
                IrValue *nonempty = irb_inst(&b, IR_BUILTIN_OP, (IrValue *const[]){p1_i, p1_ts}, 2,
                                             &(IrAttrs){.text = sv_from_cstr("cmp_sgt_Int64")}, &i1_ty, 1)->results[0];
                IrValue *inc_c = irb_inst(&b, IR_BUILTIN_OP, &nonempty, 1,
                                          &(IrAttrs){.text = sv_from_cstr("zext_Int1_Int64")}, &i64_ty, 1)->results[0];
                ncnt = irb_inst(&b, IR_BUILTIN_OP, (IrValue *const[]){p1_cnt, inc_c}, 2,
                                &(IrAttrs){.text = sv_from_cstr("add_Int64")}, &i64_ty, 1)->results[0];
            }
            irb_br(&b, p1_hdr, (IrValue *const[]){ni1, ncnt, ni1, bv}, 4);

            irb_at(&b, p1_next);
            IrValue *ni0 = irb_inst(&b, IR_BUILTIN_OP, (IrValue *const[]){p1_i, one}, 2,
                                    &(IrAttrs){.text = sv_from_cstr("add_Int64")}, &i64_ty, 1)->results[0];
            irb_br(&b, p1_hdr, (IrValue *const[]){ni0, p1_cnt, p1_ts, bv}, 4);

            irb_at(&b, p1_tail);
            IrValue *fcnt = NULL;
            if (omit_empty) {
                IrValue *rem = irb_inst(&b, IR_BUILTIN_OP, (IrValue *const[]){end_off, p1_ts}, 2,
                                        &(IrAttrs){.text = sv_from_cstr("cmp_sgt_Int64")}, &i1_ty, 1)->results[0];
                IrValue *inc_t = irb_inst(&b, IR_BUILTIN_OP, &rem, 1,
                                          &(IrAttrs){.text = sv_from_cstr("zext_Int1_Int64")}, &i64_ty, 1)->results[0];
                fcnt = irb_inst(&b, IR_BUILTIN_OP, (IrValue *const[]){p1_cnt, inc_t}, 2,
                                &(IrAttrs){.text = sv_from_cstr("add_Int64")}, &i64_ty, 1)->results[0];
            } else {
                fcnt = irb_inst(&b, IR_BUILTIN_OP, (IrValue *const[]){p1_cnt, one}, 2,
                                &(IrAttrs){.text = sv_from_cstr("add_Int64")}, &i64_ty, 1)->results[0];
            }
            irb_br(&b, alloc_bb, &fcnt, 1);

            /* Allocate [Substring] with exact slice count. */
            IrValue *total_cnt = irb_param(&b, alloc_bb, i64_ty, false, IR_NONE);
            irb_at(&b, alloc_bb);
            IrValue *alloc_n = total_cnt;
            if (word_ty != i64_ty) {
                alloc_n = irb_inst(&b, IR_BUILTIN_OP, &total_cnt, 1,
                                   &(IrAttrs){.text = sv_from_cstr("zextOrBitCast_Int64_Word")},
                                   &word_ty, 1)->results[0];
            }
            IrValue *afn = irb_inst(&b, IR_FUNCTION_REF_OP, NULL, 0,
                                    &(IrAttrs){.func = alloc_arr_fn}, NULL, 0)->results[0];
            IrInst *aap = irb_inst(&b, IR_APPLY_OP, (IrValue *const[]){afn, alloc_n}, 2,
                                   &(IrAttrs){.subs = alloc_sub}, NULL, 0);
            IrValue *out_arr = aap->results[0];
            IrValue *out_rp = aap->results[1];
            irb_br(&b, p2_hdr, (IrValue *const[]){start_off, zero, start_off}, 3);

            /* Pass 2: fill Substring elements directly. */
            IrValue *p2_i = irb_param(&b, p2_hdr, i64_ty, false, IR_NONE);
            IrValue *p2_oi = irb_param(&b, p2_hdr, i64_ty, false, IR_NONE);
            IrValue *p2_ts = irb_param(&b, p2_hdr, i64_ty, false, IR_NONE);
            irb_at(&b, p2_hdr);
            IrValue *p2_more = irb_inst(&b, IR_BUILTIN_OP, (IrValue *const[]){p2_i, end_off}, 2,
                                        &(IrAttrs){.text = sv_from_cstr("cmp_slt_Int64")}, &i1_ty, 1)->results[0];
            irb_cond_br(&b, p2_more, p2_body, p2_tail);

            irb_at(&b, p2_body);
            IrValue *b2_rp = irb_inst(&b, IR_INDEX_RAW_POINTER_OP, (IrValue *const[]){base_rp, p2_i}, 2,
                                      NULL, NULL, 0)->results[0];
            IrValue *b2_v = irb_load(&b, irb_inst(&b, IR_POINTER_TO_ADDRESS_OP, &b2_rp, 1,
                                                  &(IrAttrs){.ty = i8_ty}, NULL, 0)->results[0], IR_F_TRIVIAL);
            IrValue *is_sep2 = irb_inst(&b, IR_BUILTIN_OP, (IrValue *const[]){b2_v, sep_v}, 2,
                                        &(IrAttrs){.text = sv_from_cstr("cmp_eq_Int8")}, &i1_ty, 1)->results[0];
            IrBlock *p2_next = irb_block(&b);
            utf8_place_after(f, p2_body, p2_next);
            irb_cond_br(&b, is_sep2, p2_sep, p2_next);

            irb_at(&b, p2_next);
            IrValue *p2_ni0 = irb_inst(&b, IR_BUILTIN_OP, (IrValue *const[]){p2_i, one}, 2,
                                       &(IrAttrs){.text = sv_from_cstr("add_Int64")}, &i64_ty, 1)->results[0];
            irb_br(&b, p2_hdr, (IrValue *const[]){p2_ni0, p2_oi, p2_ts}, 3);

            irb_at(&b, p2_sep);
            IrValue *p2_ni1 = irb_inst(&b, IR_BUILTIN_OP, (IrValue *const[]){p2_i, one}, 2,
                                       &(IrAttrs){.text = sv_from_cstr("add_Int64")}, &i64_ty, 1)->results[0];
            if (omit_empty) {
                IrValue *ne2 = irb_inst(&b, IR_BUILTIN_OP, (IrValue *const[]){p2_i, p2_ts}, 2,
                                        &(IrAttrs){.text = sv_from_cstr("cmp_sgt_Int64")}, &i1_ty, 1)->results[0];
                IrBlock *p2_skip = irb_block(&b);
                utf8_place_after(f, p2_sep, p2_skip);
                irb_cond_br(&b, ne2, p2_emit, p2_skip);
                irb_at(&b, p2_skip);
                irb_br(&b, p2_hdr, (IrValue *const[]){p2_ni1, p2_oi, p2_ni1}, 3);
            } else {
                irb_br(&b, p2_emit, NULL, 0);
            }

            irb_at(&b, p2_emit);
            utf8_emit_write_substring(&b, out_rp, p2_oi, p2_ts, p2_i, str_ad, str_ty, i64_ty);
            IrValue *p2_oi1 = irb_inst(&b, IR_BUILTIN_OP, (IrValue *const[]){p2_oi, one}, 2,
                                       &(IrAttrs){.text = sv_from_cstr("add_Int64")}, &i64_ty, 1)->results[0];
            irb_br(&b, p2_hdr, (IrValue *const[]){p2_ni1, p2_oi1, p2_ni1}, 3);

            irb_at(&b, p2_tail);
            if (omit_empty) {
                IrValue *rem2 = irb_inst(&b, IR_BUILTIN_OP, (IrValue *const[]){end_off, p2_ts}, 2,
                                         &(IrAttrs){.text = sv_from_cstr("cmp_sgt_Int64")}, &i1_ty, 1)->results[0];
                irb_cond_br(&b, rem2, p2_emit_t, fast_done);
            } else {
                irb_br(&b, p2_emit_t, NULL, 0);
            }

            irb_at(&b, p2_emit_t);
            utf8_emit_write_substring(&b, out_rp, p2_oi, p2_ts, end_off, str_ad, str_ty, i64_ty);
            irb_br(&b, fast_done, NULL, 0);

            irb_at(&b, fast_done);
            irb_inst(&b, IR_DESTROY_ADDR_OP, &src_ad, 1, NULL, NULL, 0);
            irb_br(&b, cont_bb, &out_arr, 1);

            /* slow_bb: original generic Collection.split call consumes src_ad. */
            irb_at(&b, slow_bb);
            IrValue *sops[5] = {orig_callee, sep_ad, max_v, omit_v, src_ad};
            IrInst *sap = irb_inst(&b, IR_APPLY_OP, sops, 5, &orig_at, NULL, 0);
            sap->at.flags |= IR_F_IMPLICIT;
            IrValue *sres = sap->results[0];
            irb_br(&b, cont_bb, &sres, 1);

            changed = true;
            rewrites++;
            break;
        }
    }
    if (changed) ir_preds(f);
    return changed;
}

typedef struct Utf8CursorKey {
    IrValue *base;
    const Dcl *field;
} Utf8CursorKey;

static bool utf8_cursor_eq(Utf8CursorKey a, Utf8CursorKey b) {
    return a.base == b.base && a.field == b.field;
}

static bool utf8_is_int_value_lit(const IrValue *v, int64_t *out) {
    if (!v || !v->def || v->def->op != IR_INTEGER_LITERAL_OP) return false;
    *out = (int64_t)v->def->at.number;
    return true;
}

static bool utf8_extract_cursor_key(IrValue *addr, Utf8CursorKey *out) {
    while (addr && addr->def && addr->def->op == IR_BEGIN_ACCESS_OP &&
           addr->def->operand_count == 1)
        addr = addr->def->operands[0];
    if (!addr || !addr->is_addr || !is_swift_int_ty(addr->ty)) return false;
    if (addr->def && addr->def->op == IR_STRUCT_ELEMENT_ADDR_OP &&
        addr->def->operand_count == 1 && addr->def->at.decl) {
        IrValue *p = addr->def->operands[0];
        while (p && p->def && p->def->op == IR_BEGIN_ACCESS_OP && p->def->operand_count == 1)
            p = p->def->operands[0];
        if (!p->def && p->block == p->block->func->blocks.items[0] && p->is_addr) {
            out->base = p;
            out->field = addr->def->at.decl;
            return true;
        }
    }
    if (!addr->def && addr->block == addr->block->func->blocks.items[0] && addr->is_addr) {
        out->base = addr;
        out->field = NULL;
        return true;
    }
    return false;
}

static bool utf8_unwrap_load_cursor(IrValue *v, Utf8CursorKey *out) {
    for (int step = 0; step < 6 && v && v->def; step++) {
        IrOp op = v->def->op;
        if ((op == IR_STRUCT_EXTRACT_OP || op == IR_STRUCT_OP ||
             op == IR_COPY_VALUE_OP || op == IR_MOVE_VALUE_OP ||
             op == IR_UNCHECKED_OWNERSHIP_OP) && v->def->operand_count == 1) {
            v = v->def->operands[0];
            continue;
        }
        if (op == IR_LOAD_OP && v->def->operand_count == 1)
            return utf8_extract_cursor_key(v->def->operands[0], out);
        break;
    }
    return false;
}

static IrValue *utf8_unwrap_int_val(IrValue *v) {
    for (int step = 0; step < 6 && v && v->def; step++) {
        if ((v->def->op == IR_STRUCT_EXTRACT_OP || v->def->op == IR_STRUCT_OP ||
             v->def->op == IR_COPY_VALUE_OP || v->def->op == IR_MOVE_VALUE_OP ||
             v->def->op == IR_UNCHECKED_OWNERSHIP_OP) && v->def->operand_count == 1) {
            v = v->def->operands[0];
            continue;
        }
        break;
    }
    return v;
}

static IrValue *utf8_unwrap_addr_root(IrValue *v) {
    for (int step = 0; step < 8 && v && v->def; step++) {
        if ((v->def->op == IR_BEGIN_ACCESS_OP || v->def->op == IR_STRUCT_ELEMENT_ADDR_OP ||
             v->def->op == IR_TUPLE_ELEMENT_ADDR_OP) && v->def->operand_count >= 1) {
            v = v->def->operands[0];
            continue;
        }
        break;
    }
    return v;
}

static bool utf8_callee_is_sym(const IrValue *callee, const char *sym) {
    return callee && callee->def && callee->def->op == IR_FUNCTION_REF_OP &&
           callee->def->at.func && callee->def->at.func->symbol &&
           strcmp(callee->def->at.func->symbol, sym) == 0;
}

static bool utf8_is_non_escaping_local_arr_append(const IrFunc *f, const IrInst *ci,
                                                  Utf8CursorKey ck) {
    if (!f || !ci || ci->op != IR_APPLY_OP || ci->result_count != 0 || ci->operand_count != 3)
        return false;
    if (!utf8_callee_is_sym(ci->operands[0], "$sSa6appendyyxnF")) return false;
    const Ty *et = ci->operands[1] ? ci->operands[1]->ty : NULL;
    if (!et || !ty_is(et, TY_NOMINAL) || !et->as.nominal.decl ||
        !et->as.nominal.decl->parent ||
        !sv_same_cstr(et->as.nominal.decl->parent->name, "Swift"))
        return false;
    StrView en = et->as.nominal.decl->name;
    if (!sv_same_cstr(en, "UInt8") && !sv_same_cstr(en, "Int8") &&
        !sv_same_cstr(en, "UInt16") && !sv_same_cstr(en, "Int16") &&
        !sv_same_cstr(en, "UInt32") && !sv_same_cstr(en, "Int32") &&
        !sv_same_cstr(en, "UInt64") && !sv_same_cstr(en, "Int64") &&
        !sv_same_cstr(en, "Int") && !sv_same_cstr(en, "UInt") &&
        !sv_same_cstr(en, "Bool"))
        return false;
    IrValue *arr_r = utf8_unwrap_addr_root(ci->operands[2]);
    if (!arr_r || !arr_r->def || arr_r->def->op != IR_ALLOC_STACK_OP || arr_r == ck.base)
        return false;
    for (uint32_t bi = 0; bi < f->blocks.count; bi++) {
        for (const IrInst *u = f->blocks.items[bi]->first; u; u = u->next) {
            for (uint32_t o = 0; o < u->operand_count; o++) {
                if (u->operands[o] != arr_r) continue;
                if (u->op == IR_STORE_OP && u->operands[0] == arr_r) return false;
                if (u->op == IR_BEGIN_ACCESS_OP || u->op == IR_END_ACCESS_OP ||
                    u->op == IR_STRUCT_ELEMENT_ADDR_OP || u->op == IR_LOAD_OP ||
                    u->op == IR_LOAD_BORROW_OP || u->op == IR_STORE_OP ||
                    u->op == IR_DEALLOC_STACK_OP || u->op == IR_DEBUG_VALUE_OP ||
                    u->op == IR_FIX_LIFETIME_OP || u->op == IR_DESTROY_ADDR_OP)
                    continue;
                if (u->op == IR_APPLY_OP && u->operand_count >= 1 &&
                    (utf8_callee_is_sym(u->operands[0], "$sSa6appendyyxnF") ||
                     utf8_callee_is_sym(u->operands[0], "$sSa15reserveCapacityyySiF") ||
                     utf8_callee_is_sym(u->operands[0], "$sSa9removeAll15keepingCapacityySb_tF")))
                    continue;
                return false;
            }
        }
    }
    return true;
}

static bool utf8_is_hnn_slow_block(const IrBlock *bb, const IrValue *h_nn) {
    if (!bb || !h_nn || bb->preds.count != 1) return false;
    const IrBlock *pr = bb->preds.items[0];
    if (!pr || !pr->last || pr->last->op != IR_COND_BR_OP || pr->last->at.succ_count != 2)
        return false;
    return pr->last->operands[0] == h_nn && pr->last->at.succs[0].block == bb &&
           pr->last->at.succs[1].block != bb;
}

static bool utf8_may_clobber_cursor(const IrFunc *f, const IrInst *ci, Utf8CursorKey ck) {
    if (ir_may_call(ci)) {
        if (ci->operand_count >= 1 &&
            utf8_callee_is_sym(ci->operands[0], "swift_isUniquelyReferenced_nonNull_native"))
            return false;
        if (utf8_is_non_escaping_local_arr_append(f, ci, ck)) return false;
        return true;
    }
    if (ci->op != IR_STORE_OP || ci->operand_count != 2) return false;
    Utf8CursorKey dst;
    if (utf8_extract_cursor_key(ci->operands[1], &dst))
        return utf8_cursor_eq(dst, ck);
    IrValue *r = utf8_unwrap_addr_root(ci->operands[1]);
    if (r && r->def && (r->def->op == IR_ALLOC_STACK_OP ||
                        r->def->op == IR_POINTER_TO_ADDRESS_OP))
        return false;
    return true;
}

static bool utf8_match_ub_eq_hoisted_cnt(const IrValue *ub, const IrValue *h_nonnat_p,
                                         const IrValue *h_cnt_p) {
    if (!ub || !h_cnt_p) return false;
    if (ub == h_cnt_p) return true;
    for (int depth = 0; depth < 6 && ub && ub->def; depth++) {
        const IrInst *d = ub->def;
        if ((d->op == IR_STRUCT_OP || d->op == IR_STRUCT_EXTRACT_OP ||
             d->op == IR_COPY_VALUE_OP || d->op == IR_MOVE_VALUE_OP ||
             d->op == IR_UNCHECKED_OWNERSHIP_OP) && d->operand_count == 1) {
            ub = d->operands[0];
            if (ub == h_cnt_p) return true;
            continue;
        }
        break;
    }
    if (!ub || ub->def || !ub->block || ub->block->preds.count != 2) return false;
    const IrBlock *cb = ub->block;
    uint32_t pi = UINT32_MAX;
    for (uint32_t i = 0; i < cb->params.count; i++)
        if (cb->params.items[i] == ub) { pi = i; break; }
    if (pi == UINT32_MAX) return false;
    for (int swap = 0; swap < 2; swap++) {
        const IrBlock *fb = cb->preds.items[swap];
        const IrBlock *sb = cb->preds.items[1 - swap];
        if (!fb || !sb || sb->preds.count != 1) continue;
        /* Case 1: direct `cond_br h_nonnat_p, sb, cb(struct(h_cnt_p))` (empty fast block folded). */
        if (sb->preds.items[0] == fb && fb->last && fb->last->op == IR_COND_BR_OP &&
            fb->last->at.succ_count == 2 && fb->last->operands[0] == h_nonnat_p &&
            fb->last->at.succs[0].block == sb && fb->last->at.succs[1].block == cb &&
            fb->last->at.succs[1].count > pi) {
            const IrValue *fv = fb->last->operands[fb->last->at.succs[1].first + pi];
            while (fv && fv->def && fv->def->op == IR_STRUCT_OP && fv->def->operand_count == 1)
                fv = fv->def->operands[0];
            if (fv == h_cnt_p) return true;
        }
        /* Case 2: diamond `eb -> {sb, fb} -> cb` where `fb` passes `struct(h_cnt_p)`. */
        if (fb->preds.count != 1) continue;
        const IrBlock *eb = fb->preds.items[0];
        if (eb != sb->preds.items[0] || !eb->last || eb->last->op != IR_COND_BR_OP ||
            eb->last->at.succ_count != 2) continue;
        if (eb->last->operands[0] != h_nonnat_p ||
            eb->last->at.succs[0].block != sb ||
            eb->last->at.succs[1].block != fb) continue;
        if (!fb->last || fb->last->op != IR_BR_OP || fb->last->at.succ_count != 1 ||
            fb->last->at.succs[0].block != cb || fb->last->at.succs[0].count <= pi) continue;
        const IrValue *fv = fb->last->operands[fb->last->at.succs[0].first + pi];
        while (fv && fv->def && fv->def->op == IR_STRUCT_OP && fv->def->operand_count == 1)
            fv = fv->def->operands[0];
        if (fv == h_cnt_p) return true;
    }
    return false;
}

/* Match a hoisted invariant-array `(h_nonnat_p, h_cnt_p)` pair from
 * `hoist_invariant_struct_array_checks` / `hoist_invariant_param_array_checks`. */
static bool utf8_match_hoisted_nonnat_cnt(const IrValue *nonnat_p, const IrValue **cnt_out) {
    if (!nonnat_p || nonnat_p->def || !nonnat_p->block || nonnat_p->block->params.count != 3 ||
        nonnat_p->block->params.items[0] != nonnat_p || nonnat_p->block->preds.count != 2)
        return false;
    const IrBlock *jb = nonnat_p->block;
    for (int swap = 0; swap < 2; swap++) {
        const IrBlock *fb = jb->preds.items[swap];
        if (!fb || !fb->last || fb->last->op != IR_BR_OP || fb->last->at.succ_count != 1 ||
            fb->last->at.succs[0].block != jb || fb->last->at.succs[0].count != 3)
            continue;
        IrValue *cv = fb->last->operands[fb->last->at.succs[0].first + 2];
        if (cv && cv->def && cv->def->op == IR_LOAD_OP && (cv->def->at.flags & IR_F_TRIVIAL)) {
            *cnt_out = jb->params.items[2];
            return true;
        }
    }
    return false;
}

/* True if there is no clobber of `ck` along any path inside `lblocks` from
 * `from_inst->next` in `from_bb` to `stop_inst` in `target_bb` (skipping
 * `h_nonnat_p` slow blocks and forbidding cycles revisiting `target_bb`). */
static bool utf8_no_clobber_between(const IrFunc *f, Arena *arena, IrDom *dom,
                                    IrBlock *from_bb, const IrInst *from_inst,
                                    IrBlock *target_bb, const IrInst *stop_inst,
                                    Utf8CursorKey ck, const IrValue *h_nonnat_p) {
    if (!from_bb || !target_bb) return false;
    if (from_bb == target_bb) {
        if (!from_inst) return false;
        for (const IrInst *pi = from_inst->next; pi; pi = pi->next) {
            if (pi == stop_inst) return true;
            if (utf8_may_clobber_cursor(f, pi, ck)) return false;
        }
        return stop_inst == NULL;
    }
    if (!ir_dominates(dom, from_bb, target_bb)) return false;
    for (const IrInst *pi = from_inst ? from_inst->next : from_bb->first; pi; pi = pi->next)
        if (utf8_may_clobber_cursor(f, pi, ck)) return false;
    for (const IrInst *pi = target_bb->first; pi && pi != stop_inst; pi = pi->next)
        if (utf8_may_clobber_cursor(f, pi, ck)) return false;
    uint32_t bcap = f->block_count ? f->block_count : 1;
    bool *vis = ONE_NEW_N(arena, bool, bcap);
    ONE_VEC(IrBlock *) wl = {0};
    for (uint32_t p = 0; p < target_bb->preds.count; p++) {
        IrBlock *pb = target_bb->preds.items[p];
        if (!pb || pb->id >= bcap || pb == target_bb || !ir_dominates(dom, from_bb, pb))
            return false;
        if (!vis[pb->id]) { vis[pb->id] = true; *ONE_PUSH(arena, &wl) = pb; }
    }
    for (uint32_t q = 0; q < wl.count; q++) {
        IrBlock *cb = wl.items[q];
        if (cb == from_bb) continue;
        if (!utf8_is_hnn_slow_block(cb, h_nonnat_p)) {
            for (const IrInst *pi = cb->first; pi; pi = pi->next)
                if (utf8_may_clobber_cursor(f, pi, ck)) return false;
        }
        for (uint32_t p = 0; p < cb->preds.count; p++) {
            IrBlock *pb = cb->preds.items[p];
            if (!pb || pb->id >= bcap || pb == target_bb || !ir_dominates(dom, from_bb, pb))
                return false;
            if (!vis[pb->id]) { vis[pb->id] = true; *ONE_PUSH(arena, &wl) = pb; }
        }
    }
    return true;
}

/* True if SSA Int64 value `v` equals `load(ck)` at `stop_inst` in `target_bb`:
 * either `v` is directly extracted from a `load(ck)`, or `v` is the value
 * directly stored to `ck` at a dominating `store` with no intervening clobber
 * of `ck` along any path from that load/store to `stop_inst`. */
static bool utf8_val_eq_cursor_at(const IrFunc *f, Arena *arena, IrDom *dom,
                                  IrBlock *const *lblocks, uint32_t lcount,
                                  IrValue *v, Utf8CursorKey ck,
                                  IrBlock *target_bb, const IrInst *stop_inst,
                                  const IrValue *h_nonnat_p) {
    if (!v || !v->def) return false;
    Utf8CursorKey gck;
    if (utf8_unwrap_load_cursor(v, &gck) && utf8_cursor_eq(gck, ck)) {
        const IrInst *ld = v->def;
        while (ld && ld->op == IR_STRUCT_EXTRACT_OP && ld->operand_count == 1 && ld->operands[0]->def)
            ld = ld->operands[0]->def;
        if (ld && ld->block &&
            utf8_no_clobber_between(f, arena, dom, ld->block, ld,
                                    target_bb, stop_inst, ck, h_nonnat_p))
            return true;
    }
    for (uint32_t li = 0; li < lcount; li++) {
        IrBlock *sb = lblocks[li];
        if (!sb || !ir_dominates(dom, sb, target_bb)) continue;
        for (const IrInst *st = sb->first; st; st = st->next) {
            if (st->op != IR_STORE_OP || st->operand_count != 2) continue;
            Utf8CursorKey dck;
            if (!utf8_extract_cursor_key(st->operands[1], &dck) || !utf8_cursor_eq(dck, ck))
                continue;
            const IrValue *sv = utf8_unwrap_int_val(st->operands[0]);
            if (sv == v &&
                utf8_no_clobber_between(f, arena, dom, sb, st,
                                        target_bb, stop_inst, ck, h_nonnat_p))
                return true;
        }
    }
    return false;
}

/* True if `fb`'s `cmp_slt_Int64(load(ck), h_cnt)` guard dominates `target_bb` with
 * no clobber of `ck` on any path from `s0` to `target_bb` (and no cycle revisiting
 * `target_bb` inside `s0`'s dominated region). */
static bool utf8_dom_guarded_lt_cnt(const IrFunc *f, Arena *arena, IrDom *dom,
                                    IrBlock *const *lblocks, uint32_t lcount,
                                    IrBlock *target_bb, const IrInst *stop_inst,
                                    Utf8CursorKey ck, const IrValue *h_nonnat_p,
                                    const IrValue *h_cnt_p) {
    uint32_t bcap = f->block_count ? f->block_count : 1;
    for (const IrInst *pi = target_bb->first; pi && pi != stop_inst; pi = pi->next)
        if (utf8_may_clobber_cursor(f, pi, ck)) return false;
    for (uint32_t gi = 0; gi < lcount; gi++) {
        IrBlock *pr = lblocks[gi];
        if (!pr->last || pr->last->op != IR_COND_BR_OP || pr->last->at.succ_count != 2)
            continue;
        IrBlock *s0 = pr->last->at.succs[0].block;
        IrBlock *s1 = pr->last->at.succs[1].block;
        if (!s0 || s0 == s1 || s0->preds.count != 1 || !ir_dominates(dom, s0, target_bb))
            continue;
        IrValue *cv = pr->last->operands[0];
        if (!cv || !cv->def || cv->def->op != IR_BUILTIN_OP ||
            !sv_same_cstr(cv->def->at.text, "cmp_slt_Int64") ||
            cv->def->operand_count != 2)
            continue;
        if (!utf8_val_eq_cursor_at(f, arena, dom, lblocks, lcount,
                                   cv->def->operands[0], ck, pr, cv->def, h_nonnat_p))
            continue;
        if (!utf8_match_ub_eq_hoisted_cnt(cv->def->operands[1], h_nonnat_p, h_cnt_p))
            continue;
        bool clob = false;
        for (const IrInst *pi = cv->def->next; pi; pi = pi->next)
            if (utf8_may_clobber_cursor(f, pi, ck)) { clob = true; break; }
        if (clob) continue;
        if (target_bb == s0) return true;
        bool *vis = ONE_NEW_N(arena, bool, bcap);
        ONE_VEC(IrBlock *) wl = {0};
        bool path_ok = true;
        for (uint32_t p = 0; p < target_bb->preds.count; p++) {
            IrBlock *pb = target_bb->preds.items[p];
            if (!pb || pb->id >= bcap || pb == target_bb || !ir_dominates(dom, s0, pb)) {
                path_ok = false; break;
            }
            if (!vis[pb->id]) { vis[pb->id] = true; *ONE_PUSH(arena, &wl) = pb; }
        }
        for (uint32_t q = 0; q < wl.count && path_ok; q++) {
            IrBlock *cb = wl.items[q];
            if (!utf8_is_hnn_slow_block(cb, h_nonnat_p)) {
                for (const IrInst *pi = cb->first; pi; pi = pi->next)
                    if (utf8_may_clobber_cursor(f, pi, ck)) { path_ok = false; break; }
            }
            if (!path_ok || cb == s0) continue;
            for (uint32_t p = 0; p < cb->preds.count; p++) {
                IrBlock *pb = cb->preds.items[p];
                if (!pb || pb->id >= bcap || pb == target_bb || !ir_dominates(dom, s0, pb)) {
                    path_ok = false; break;
                }
                if (!vis[pb->id]) { vis[pb->id] = true; *ONE_PUSH(arena, &wl) = pb; }
            }
        }
        if (path_ok) return true;
    }
    return false;
}

static bool utf8_s0_must_trap_if_neg(const IrBlock *s0, Utf8CursorKey ck,
                                     const IrValue *h_nonnat_p, const IrValue *h_cnt_p) {
    const IrBlock *cur = s0;
    for (int depth = 0; depth < 6 && cur; depth++) {
        for (const IrInst *it = cur->first; it; it = it->next) {
            if (it->op == IR_COND_FAIL_OP && it->operand_count == 1) {
                const IrValue *cv = it->operands[0];
                Utf8CursorKey cck;
                if (cv && cv->def && cv->def->op == IR_BUILTIN_OP &&
                    sv_same_cstr(cv->def->at.text, "cmp_uge_Int64") &&
                    cv->def->operand_count == 2 &&
                    utf8_unwrap_load_cursor(cv->def->operands[0], &cck) &&
                    utf8_cursor_eq(cck, ck) &&
                    cv->def->operands[1] == h_cnt_p)
                    return true;
                return false;
            }
            if (ir_may_call(it)) return false;
            if (it->op == IR_STORE_OP && it->operand_count == 2) {
                Utf8CursorKey d;
                if (utf8_extract_cursor_key(it->operands[1], &d) && utf8_cursor_eq(d, ck))
                    return false;
            }
        }
        if (!cur->last) return false;
        if (cur->last->op == IR_BR_OP && cur->last->at.succ_count == 1 &&
            cur->last->at.succs[0].count == 0) {
            cur = cur->last->at.succs[0].block;
            continue;
        }
        if (cur->last->op == IR_COND_BR_OP && cur->last->at.succ_count == 2 &&
            cur->last->operands[0] == h_nonnat_p &&
            cur->last->at.succs[1].count == 0) {
            cur = cur->last->at.succs[1].block;
            continue;
        }
        return false;
    }
    return false;
}

/* Eliminate `cond_fail(cmp_uge_Int64(load(ck), h_cnt_p))` bounds checks inside loops
 * reading from a hoisted invariant array `(h_nonnat_p, h_cnt_p)` when:
 *   - every store to `ck` inside the loop is `sadd_with_overflow(ck, K)` or
 *     `cmp_slt(ck, h_cnt_p)`-guarded `add(ck, K)` (`0 <= K <= 16`), with no aliasing
 *     calls/stores (non-escaping local trivial `Array.append` allowed), and
 *   - the loop header guards `ck < h_cnt_p` and immediately traps on negative `ck`,
 *     so emitting `cond_fail(!h_nonnat_p && ck < 0)` once in the preheader preserves
 *     exact trapping semantics while proving `0 <= ck` on every iteration. */
static bool elim_guarded_struct_cursor_oob(IrModule *m, IrFunc *f, Arena *arena) {
    if (!m->cx || !m->cx->options || m->cx->options->optimize != ONE_LEVEL_SPEED) return false;
    if (f->blocks.count < 3) return false;
    const Ty *i1_ty = ty_builtin(m->cx, "Int1");
    const Ty *i64_ty = ty_builtin(m->cx, "Int64");
    if (!i1_ty || !i64_ty) return false;

    ir_preds(f);
    IrDom *dom = ir_dom(f, arena);
    if (!dom) return false;
    uint32_t bcap = f->block_count ? f->block_count : 1;
    bool changed = false;

    for (uint32_t bi = 0; bi < f->blocks.count; bi++) {
        IrBlock *hdr = f->blocks.items[bi];
        if (!hdr || hdr == f->blocks.items[0] || hdr->id >= bcap) continue;
        /* Collect natural loop blocks for `hdr`. */
        bool has_back = false;
        bool *in_l = ONE_NEW_N(arena, bool, bcap);
        ONE_VEC(IrBlock *) lblocks = {0};
        in_l[hdr->id] = true;
        *ONE_PUSH(arena, &lblocks) = hdr;
        for (uint32_t ti = 0; ti < f->blocks.count; ti++) {
            IrBlock *tail = f->blocks.items[ti];
            if (!tail->last || !tail->last->at.succ_count) continue;
            bool back = false;
            for (uint32_t s = 0; s < tail->last->at.succ_count; s++) {
                if (tail->last->at.succs[s].block == hdr && ir_dominates(dom, hdr, tail)) {
                    back = true; break;
                }
            }
            if (!back || tail->id >= bcap) continue;
            has_back = true;
            if (!in_l[tail->id]) {
                in_l[tail->id] = true;
                *ONE_PUSH(arena, &lblocks) = tail;
                for (uint32_t q = lblocks.count - 1; q < lblocks.count; q++) {
                    IrBlock *cur = lblocks.items[q];
                    if (cur == hdr) continue;
                    for (uint32_t p = 0; p < cur->preds.count; p++) {
                        IrBlock *pb = cur->preds.items[p];
                        if (!pb || pb->id >= bcap || in_l[pb->id] || !ir_dominates(dom, hdr, pb))
                            continue;
                        in_l[pb->id] = true;
                        *ONE_PUSH(arena, &lblocks) = pb;
                    }
                }
            }
        }
        if (!has_back) continue;

        /* Find unique outside preheader ending in `br hdr`. */
        IrBlock *pre_hdr = NULL;
        uint32_t n_out = 0;
        for (uint32_t p = 0; p < hdr->preds.count; p++) {
            IrBlock *pr = hdr->preds.items[p];
            if (pr && pr->id < bcap && !in_l[pr->id]) { pre_hdr = pr; n_out++; }
        }
        if (n_out != 1 || !pre_hdr || !pre_hdr->last || pre_hdr->last->op != IR_BR_OP ||
            pre_hdr->last->at.succ_count != 1 || pre_hdr->last->at.succs[0].block != hdr)
            continue;

        /* Identify candidate `(ck, h_nonnat_p, h_cnt_p)` triples inside this loop. */
        typedef struct Cand {
            Utf8CursorKey ck;
            const IrValue *h_nonnat_p;
            const IrValue *h_cnt_p;
            bool guarded;
        } Cand;
        Cand cands[4];
        uint32_t nc = 0;
        for (uint32_t li = 0; li < lblocks.count && nc < 4; li++) {
            IrBlock *bb = lblocks.items[li];
            if (bb->preds.count != 1) continue;
            IrBlock *pr = bb->preds.items[0];
            if (!pr->last || pr->last->op != IR_COND_BR_OP || pr->last->at.succ_count != 2 ||
                pr->last->at.succs[1].block != bb)
                continue;
            const IrValue *h_cnt = NULL;
            const IrValue *h_nn = pr->last->operands[0];
            if (!utf8_match_hoisted_nonnat_cnt(h_nn, &h_cnt)) continue;
            if (!ir_dominates(dom, h_nn->block, pre_hdr)) continue;
            for (const IrInst *ci = bb->first; ci; ci = ci->next) {
                if (ci->op != IR_COND_FAIL_OP || ci->operand_count != 1) continue;
                const IrValue *cv = ci->operands[0];
                if (!cv || !cv->def || cv->def->op != IR_BUILTIN_OP ||
                    !sv_same_cstr(cv->def->at.text, "cmp_uge_Int64") ||
                    cv->def->operand_count != 2 || cv->def->operands[1] != h_cnt)
                    continue;
                Utf8CursorKey ck;
                if (!utf8_unwrap_load_cursor(cv->def->operands[0], &ck)) continue;
                bool dup = false;
                for (uint32_t k = 0; k < nc; k++)
                    if (utf8_cursor_eq(cands[k].ck, ck) && cands[k].h_nonnat_p == h_nn)
                        dup = true;
                if (!dup && nc < 4)
                    cands[nc++] = (Cand){.ck = ck, .h_nonnat_p = h_nn, .h_cnt_p = h_cnt, .guarded = false};
            }
        }
        if (!nc) continue;

        for (uint32_t k = 0; k < nc; k++) {
            Utf8CursorKey ck = cands[k].ck;
            const IrValue *h_nn = cands[k].h_nonnat_p;
            const IrValue *h_cnt = cands[k].h_cnt_p;
            /* Verify loop preserves `ck >= 0`. */
            bool ok = true;
            for (uint32_t li = 0; li < lblocks.count && ok; li++) {
                IrBlock *fb = lblocks.items[li];
                if (utf8_is_hnn_slow_block(fb, h_nn)) continue;
                for (const IrInst *st = fb->first; st && ok; st = st->next) {
                    if (ir_may_call(st)) {
                        if (st->operand_count >= 1 &&
                            utf8_callee_is_sym(st->operands[0], "swift_isUniquelyReferenced_nonNull_native"))
                            continue;
                        if (utf8_is_non_escaping_local_arr_append(f, st, ck)) continue;
                        ok = false;
                        break;
                    }
                    if (st->op != IR_STORE_OP || st->operand_count != 2) continue;
                    Utf8CursorKey dst;
                    if (utf8_extract_cursor_key(st->operands[1], &dst)) {
                        if (!utf8_cursor_eq(dst, ck)) continue;
                        IrValue *sv = utf8_unwrap_int_val(st->operands[0]);
                        const IrInst *sd = sv ? sv->def : NULL;
                        const IrInst *ovf = (sd && sd->op == IR_TUPLE_EXTRACT_OP &&
                                             sd->at.index == 0 && sd->operands[0]->def)
                                            ? sd->operands[0]->def : NULL;
                        int64_t kv = 0;
                        Utf8CursorKey lck;
                        if (ovf && ovf->op == IR_BUILTIN_OP &&
                            sv_same_cstr(ovf->at.text, "sadd_with_overflow_Int64") &&
                            utf8_unwrap_load_cursor(ovf->operands[0], &lck) &&
                            utf8_cursor_eq(lck, ck) &&
                            utf8_is_int_value_lit(ovf->operands[1], &kv) && kv >= 0 && kv <= 16)
                            continue;
                        if (sd && sd->op == IR_BUILTIN_OP &&
                            sv_same_cstr(sd->at.text, "add_Int64") &&
                            utf8_unwrap_load_cursor(sd->operands[0], &lck) &&
                            utf8_cursor_eq(lck, ck) &&
                            utf8_is_int_value_lit(sd->operands[1], &kv) && kv >= 0 && kv <= 16 &&
                            utf8_dom_guarded_lt_cnt(f, arena, dom, lblocks.items, lblocks.count,
                                                    fb, st, ck, h_nn, h_cnt))
                            continue;
                        ok = false;
                        break;
                    }
                    if (utf8_may_clobber_cursor(f, st, ck)) ok = false;
                }
            }
            if (!ok) continue;

            /* Verify `hdr` (or chain through `br` / `cond_br h_nn` count diamond) checks
             * `ck < h_cnt` and immediately traps if `ck < 0` on the native path. */
            bool pre_trap_ok = false;
            const IrBlock *hc = hdr;
            for (int depth = 0; depth < 6 && hc; depth++) {
                if (hc->last && hc->last->op == IR_COND_BR_OP && hc->last->at.succ_count == 2) {
                    IrValue *cv = hc->last->operands[0];
                    Utf8CursorKey gck;
                    if (cv == h_nn) {
                        const IrBlock *fb = hc->last->at.succs[1].block;
                        bool safe = (fb != NULL);
                        for (const IrInst *pi = hc->first; safe && pi != hc->last; pi = pi->next)
                            if (utf8_may_clobber_cursor(f, pi, ck)) safe = false;
                        if (safe && fb->last && fb->last->op == IR_BR_OP &&
                            fb->last->at.succ_count == 1) {
                            for (const IrInst *pi = fb->first; pi != fb->last; pi = pi->next)
                                if (utf8_may_clobber_cursor(f, pi, ck)) { safe = false; break; }
                            if (safe) {
                                hc = fb->last->at.succs[0].block;
                                continue;
                            }
                        } else if (safe) {
                            hc = fb;
                            continue;
                        }
                        break;
                    }
                    if (cv && cv->def && cv->def->op == IR_BUILTIN_OP &&
                        sv_same_cstr(cv->def->at.text, "cmp_slt_Int64") &&
                        cv->def->operand_count == 2 &&
                        utf8_unwrap_load_cursor(cv->def->operands[0], &gck) &&
                        utf8_cursor_eq(gck, ck) &&
                        utf8_match_ub_eq_hoisted_cnt(cv->def->operands[1], h_nn, h_cnt) &&
                        utf8_s0_must_trap_if_neg(hc->last->at.succs[0].block, ck, h_nn, h_cnt)) {
                        pre_trap_ok = true;
                        break;
                    }
                    break;
                }
                if (hc->last && hc->last->op == IR_BR_OP && hc->last->at.succ_count == 1 &&
                    hc->last->at.succs[0].count == 0) {
                    bool safe = true;
                    for (const IrInst *pi = hc->first; pi != hc->last; pi = pi->next)
                        if (utf8_may_clobber_cursor(f, pi, ck)) { safe = false; break; }
                    if (!safe) break;
                    hc = hc->last->at.succs[0].block;
                    continue;
                }
                break;
            }
            if (!pre_trap_ok) continue;

            /* Collect all `cond_fail` instructions proven safe to remove. */
            ONE_VEC(IrInst *) to_rem = {0};
            for (uint32_t li = 0; li < lblocks.count; li++) {
                IrBlock *bb = lblocks.items[li];
                if (bb->preds.count != 1) continue;
                IrBlock *pr = bb->preds.items[0];
                if (!pr->last || pr->last->op != IR_COND_BR_OP || pr->last->at.succ_count != 2 ||
                    pr->last->at.succs[1].block != bb || pr->last->operands[0] != h_nn)
                    continue;
                for (IrInst *ci = bb->first; ci; ci = ci->next) {
                    if (ci->op != IR_COND_FAIL_OP || ci->operand_count != 1) continue;
                    const IrValue *cv = ci->operands[0];
                    if (!cv || !cv->def || cv->def->op != IR_BUILTIN_OP ||
                        !sv_same_cstr(cv->def->at.text, "cmp_uge_Int64") ||
                        cv->def->operand_count != 2 || cv->def->operands[1] != h_cnt)
                        continue;
                    Utf8CursorKey cck;
                    if (!utf8_unwrap_load_cursor(cv->def->operands[0], &cck) ||
                        !utf8_cursor_eq(cck, ck))
                        continue;
                    if (utf8_dom_guarded_lt_cnt(f, arena, dom, lblocks.items, lblocks.count,
                                                bb, ci, ck, h_nn, h_cnt)) {
                        *ONE_PUSH(arena, &to_rem) = ci;
                    }
                }
            }
            if (!to_rem.count) continue;

            /* Emit `cond_fail(and_Int1(xor_Int1(h_nn, 1), cmp_slt_Int64(load(ck), 0)))` in `pre_hdr`. */
            IrInst *pbr = pre_hdr->last;
            IrB b = {.m = m, .f = f, .block = pre_hdr, .loc = pbr->loc,
                     .scope = pbr->scope, .implicit = true};
            IrInst *tail_prev = pbr->prev;
            if (tail_prev) tail_prev->next = NULL; else pre_hdr->first = NULL;
            pre_hdr->last = tail_prev;
            pbr->prev = pbr->next = NULL;
            pbr->block = NULL;
            irb_at(&b, pre_hdr);
            IrValue *caddr = ck.field
                ? irb_inst(&b, IR_STRUCT_ELEMENT_ADDR_OP, &ck.base, 1,
                           &(IrAttrs){.decl = ck.field}, NULL, 0)->results[0]
                : ck.base;
            IrValue *cval = irb_inst(&b, IR_LOAD_OP, &caddr, 1,
                                     &(IrAttrs){.flags = IR_F_TRIVIAL}, NULL, 0)->results[0];
            const Ty *int_ty = cval->ty;
            const Dcl *vf = utf8_find_field(m->cx, int_ty, "_value");
            if (!vf) {
                /* Restore terminator cleanly on unexpected Int layout. */
                pbr->block = pre_hdr;
                pbr->prev = pre_hdr->last;
                if (pre_hdr->last) pre_hdr->last->next = pbr; else pre_hdr->first = pbr;
                pre_hdr->last = pbr;
                continue;
            }
            IrValue *cint = irb_inst(&b, IR_STRUCT_EXTRACT_OP, &cval, 1,
                                     &(IrAttrs){.decl = vf}, NULL, 0)->results[0];
            IrValue *zero = irb_int(&b, i64_ty, 0);
            IrValue *one = irb_int(&b, i1_ty, 1);
            IrValue *is_nat = irb_inst(&b, IR_BUILTIN_OP, (IrValue *const[]){(IrValue *)h_nn, one}, 2,
                                       &(IrAttrs){.text = sv_from_cstr("xor_Int1")}, &i1_ty, 1)->results[0];
            IrValue *is_neg = irb_inst(&b, IR_BUILTIN_OP, (IrValue *const[]){cint, zero}, 2,
                                       &(IrAttrs){.text = sv_from_cstr("cmp_slt_Int64")}, &i1_ty, 1)->results[0];
            IrValue *bad = irb_inst(&b, IR_BUILTIN_OP, (IrValue *const[]){is_nat, is_neg}, 2,
                                    &(IrAttrs){.text = sv_from_cstr("and_Int1")}, &i1_ty, 1)->results[0];
            (void)irb_inst(&b, IR_COND_FAIL_OP, &bad, 1,
                           &(IrAttrs){.text = sv_from_cstr("Index out of range")}, NULL, 0);
            pbr->block = pre_hdr;
            pbr->prev = pre_hdr->last;
            if (pre_hdr->last) pre_hdr->last->next = pbr; else pre_hdr->first = pbr;
            pre_hdr->last = pbr;

            for (uint32_t r = 0; r < to_rem.count; r++) {
                IrInst *cf = to_rem.items[r];
                IrValue *cv = cf->operands[0];
                ir_remove(cf);
                if (cv && cv->uses == 0 && cv->def && cv->def->block &&
                    cv->def->op == IR_BUILTIN_OP)
                    ir_remove(cv->def);
            }
            changed = true;
        }
    }
    if (changed) ir_preds(f);
    return changed;
}

/* ---- Dominated offset / nested-cursor bounds-check elimination ---- */

/* Unwrap a `load [trivial]` of a local `alloc_stack` slot back to the value
 * stored immediately before it in the same block or in its sole predecessor. */
static const IrValue *dobce_unwrap_local_load(const IrValue *v) {
    for (uint32_t step = 0; step < 3u && v && v->def; step++) {
        const IrInst *ld = v->def;
        if (ld->op != IR_LOAD_OP || ld->operand_count != 1 || !(ld->at.flags & IR_F_TRIVIAL))
            break;
        const IrValue *slot = ld->operands[0];
        if (!slot || !slot->def || slot->def->op != IR_ALLOC_STACK_OP || !ld->block)
            break;
        const IrInst *found = NULL;
        for (const IrInst *it = ld->prev; it; it = it->prev) {
            if (it->op == IR_STORE_OP && it->operand_count == 2 && it->operands[1] == slot) {
                found = it;
                break;
            }
            if ((it->op == IR_APPLY_OP || it->op == IR_BEGIN_APPLY_OP ||
                 it->op == IR_TRY_APPLY_OP) && it->operand_count >= 1) {
                for (uint32_t o = 1; o < it->operand_count; o++) {
                    if (it->operands[o] == slot) return v;
                }
            }
        }
        if (!found && ld->block->preds.count == 1 && ld->block->preds.items[0]) {
            const IrBlock *pb = ld->block->preds.items[0];
            for (const IrInst *it = pb->last; it; it = it->prev) {
                if (it->op == IR_STORE_OP && it->operand_count == 2 && it->operands[1] == slot) {
                    found = it;
                    break;
                }
                if ((it->op == IR_APPLY_OP || it->op == IR_BEGIN_APPLY_OP ||
                     it->op == IR_TRY_APPLY_OP) && it->operand_count >= 1) {
                    for (uint32_t o = 1; o < it->operand_count; o++) {
                        if (it->operands[o] == slot) return v;
                    }
                }
            }
        }
        if (!found) break;
        v = found->operands[0];
    }
    return v;
}

static bool dobce_match_add_const(const IrValue *v, const IrValue **base_out,
                                  int64_t *k_out, bool *is_wrap_add_out) {
    if (!v) return false;
    const IrValue *w = strip_int_wrap((IrValue *)dobce_unwrap_local_load(v));
    if (w && w->def && w->def->op == IR_BUILTIN_OP &&
        sv_same_cstr(w->def->at.text, "add_Int64") && w->def->operand_count == 2) {
        uint64_t c = 0;
        if (get_int_lit(w->def->operands[1], &c) && c <= 16u) {
            *base_out = strip_int_wrap((IrValue *)dobce_unwrap_local_load(w->def->operands[0]));
            *k_out = (int64_t)c;
            if (is_wrap_add_out) *is_wrap_add_out = true;
            return true;
        }
        if (get_int_lit(w->def->operands[0], &c) && c <= 16u) {
            *base_out = strip_int_wrap((IrValue *)dobce_unwrap_local_load(w->def->operands[1]));
            *k_out = (int64_t)c;
            if (is_wrap_add_out) *is_wrap_add_out = true;
            return true;
        }
    }
    *base_out = w;
    *k_out = 0;
    if (is_wrap_add_out) *is_wrap_add_out = false;
    return w != NULL;
}

static bool dobce_is_sole_pred(const IrBlock *pred, const IrBlock *dst) {
    return is_sole_live_pred(pred, dst);
}

/* True if `check_bb` is dominated by `cmp_ne_Int64(ptrtoint_Int64(base_rp), 0)`
 * and `cmp_sle_Int64(limit, hb_count)` (either in one `and_Int1` guard or
 * split across separate dominating entry edges). */
static void dobce_collect_guard(const IrValue *v, const IrValue *base_rp,
                                const IrValue *hb_count, const IrValue *limit,
                                bool *saw_nn, bool *saw_le, uint32_t depth) {
    if (!v || depth > 8u) return;
    if (v->def && v->def->op == IR_BUILTIN_OP && v->def->operand_count == 2) {
        if (sv_same_cstr(v->def->at.text, "and_Int1")) {
            dobce_collect_guard(v->def->operands[0], base_rp, hb_count, limit, saw_nn, saw_le, depth + 1u);
            dobce_collect_guard(v->def->operands[1], base_rp, hb_count, limit, saw_nn, saw_le, depth + 1u);
            return;
        }
        if (sv_same_cstr(v->def->at.text, "cmp_ne_Int64")) {
            for (int side = 0; side < 2; side++) {
                const IrValue *pa = v->def->operands[side];
                uint64_t z = 1;
                if (!get_int_lit(v->def->operands[1 - side], &z) || z != 0) continue;
                if (pa && pa->def && pa->def->op == IR_BUILTIN_OP &&
                    sv_same_cstr(pa->def->at.text, "ptrtoint_Int64") &&
                    pa->def->operand_count == 1 && pa->def->operands[0] == base_rp) {
                    *saw_nn = true;
                }
            }
        }
        if (sv_same_cstr(v->def->at.text, "cmp_sle_Int64") ||
            sv_same_cstr(v->def->at.text, "cmp_slt_Int64") ||
            sv_same_cstr(v->def->at.text, "cmp_eq_Int64")) {
            IrValue *lhs = strip_int_wrap(v->def->operands[0]);
            IrValue *rhs = strip_int_wrap(v->def->operands[1]);
            IrValue *lim = strip_int_wrap((IrValue *)limit);
            IrValue *cnt = strip_int_wrap((IrValue *)hb_count);
            if (same_int_val(lhs, lim) && same_int_val(rhs, cnt)) *saw_le = true;
            else if (sv_same_cstr(v->def->at.text, "cmp_eq_Int64") &&
                     same_int_val(lhs, cnt) && same_int_val(rhs, lim))
                *saw_le = true;
        }
    }
}

/* Also handle inverted false edges (`cmp_eq_Int64(ptrtoint(base_rp), 0)` / `cmp_sgt_Int64(limit, hb_count)`). */
static void dobce_collect_guard_false(const IrValue *v, const IrValue *base_rp,
                                      const IrValue *hb_count, const IrValue *limit,
                                      bool *saw_nn, bool *saw_le) {
    if (!v || !v->def || v->def->op != IR_BUILTIN_OP || v->def->operand_count != 2) return;
    if (sv_same_cstr(v->def->at.text, "cmp_eq_Int64")) {
        for (int side = 0; side < 2; side++) {
            const IrValue *pa = v->def->operands[side];
            uint64_t z = 1;
            if (!get_int_lit(v->def->operands[1 - side], &z) || z != 0) continue;
            if (pa && pa->def && pa->def->op == IR_BUILTIN_OP &&
                sv_same_cstr(pa->def->at.text, "ptrtoint_Int64") &&
                pa->def->operand_count == 1 && pa->def->operands[0] == base_rp) {
                *saw_nn = true;
            }
        }
    } else if (sv_same_cstr(v->def->at.text, "cmp_sgt_Int64") ||
               sv_same_cstr(v->def->at.text, "cmp_sge_Int64")) {
        if (same_int_val(strip_int_wrap(v->def->operands[0]), strip_int_wrap((IrValue *)limit)) &&
            same_int_val(strip_int_wrap(v->def->operands[1]), strip_int_wrap((IrValue *)hb_count))) {
            *saw_le = true;
        }
    }
}

/* True if every predecessor of `tb` other than `gb` is dominated by `tb`
 * (so `gb -> tb` is the sole entry edge, e.g. a loop preheader edge). */
static bool dobce_is_sole_entry_edge(const IrDom *dom, const IrBlock *gb, const IrBlock *tb) {
    if (!gb || !tb) return false;
    bool saw = false;
    for (uint32_t i = 0; i < tb->preds.count; i++) {
        const IrBlock *p = tb->preds.items[i];
        if (!p) continue;
        if (p == gb) { saw = true; continue; }
        if (p->preds.count == 0) continue;
        if (ir_dominates(dom, tb, p)) continue;
        return false;
    }
    return saw;
}

static bool dobce_has_dom_preheader_guard(const IrFunc *f, const IrDom *dom,
                                          const IrBlock *check_bb,
                                          const IrValue *base_rp,
                                          const IrValue *hb_count,
                                          const IrValue *limit) {
    if (!base_rp || !hb_count || !limit) return false;
    bool saw_nn = false, saw_le = false;
    for (uint32_t bi = 0; bi < f->blocks.count; bi++) {
        const IrBlock *gb = f->blocks.items[bi];
        const IrInst *gt = gb ? gb->last : NULL;
        if (!gt || gt->op != IR_COND_BR_OP || gt->at.succ_count != 2) continue;
        const IrBlock *tb = gt->at.succs[0].block;
        const IrBlock *fb = gt->at.succs[1].block;
        if (tb && dobce_is_sole_entry_edge(dom, gb, tb) && ir_dominates(dom, tb, check_bb))
            dobce_collect_guard(gt->operands[0], base_rp, hb_count, limit, &saw_nn, &saw_le, 0u);
        if (fb && dobce_is_sole_entry_edge(dom, gb, fb) && ir_dominates(dom, fb, check_bb))
            dobce_collect_guard_false(gt->operands[0], base_rp, hb_count, limit, &saw_nn, &saw_le);
        if (saw_nn && saw_le) return true;
    }
    return false;
}

/* True if `check_bb` is dominated by the true edge of `cmp_slt_Int64(x, limit)`
 * (or false edge of `cmp_sge_Int64(x, limit)`). */
static bool dobce_is_dom_slt_limit(const IrFunc *f, const IrDom *dom,
                                   const IrBlock *target_bb,
                                   const IrValue *x, const IrValue *limit) {
    const IrValue *xw = strip_int_wrap((IrValue *)x);
    const IrValue *lw = strip_int_wrap((IrValue *)limit);
    const IrValue *xb = NULL, *lb = NULL;
    int64_t xk = 0, lk = 0;
    dobce_match_add_const(xw, &xb, &xk, NULL);
    for (uint32_t bi = 0; bi < f->blocks.count; bi++) {
        const IrBlock *gb = f->blocks.items[bi];
        const IrInst *gt = gb ? gb->last : NULL;
        if (!gt || gt->op != IR_COND_BR_OP || gt->at.succ_count != 2) continue;
        const IrValue *gc = gt->operands[0];
        if (!gc || !gc->def || gc->def->op != IR_BUILTIN_OP || gc->def->operand_count != 2)
            continue;
        bool is_slt = sv_same_cstr(gc->def->at.text, "cmp_slt_Int64");
        bool is_sge = !is_slt && sv_same_cstr(gc->def->at.text, "cmp_sge_Int64");
        if (!is_slt && !is_sge) continue;
        if (strip_int_wrap(gc->def->operands[1]) != lw) continue;
        const IrBlock *ok_bb = is_slt ? gt->at.succs[0].block : gt->at.succs[1].block;
        if (!ok_bb || !dobce_is_sole_pred(gb, ok_bb) || !ir_dominates(dom, ok_bb, target_bb))
            continue;
        const IrValue *gl = strip_int_wrap((IrValue *)dobce_unwrap_local_load(gc->def->operands[0]));
        if (gl == xw) return true;
        if (dobce_match_add_const(gl, &lb, &lk, NULL) && lb == xb && lk == xk)
            return true;
    }
    return false;
}

/* Optimistically prove `v >= 0` (given that any `add_Int64` along a guarded
 * path cannot exceed `limit <= INT64_MAX - max_delta`). */
static bool dobce_is_nonneg_rec(const IrFunc *f, const IrDom *dom,
                                const IrBlock *at_bb, const IrValue *v,
                                const IrValue *limit, bool *vis_val, uint32_t vcap,
                                bool *needs_lim_ovf, uint32_t depth) {
    if (!v || depth > 12u) return false;
    const IrValue *vu = dobce_unwrap_local_load(v);
    const IrValue *w = strip_int_wrap((IrValue *)vu);
    if (!w) return false;
    uint64_t lit = 0;
    if (get_int_lit(w, &lit))
        return lit <= (uint64_t)INT64_MAX;
    if (w->id >= vcap) return false;
    if (vis_val[w->id]) return true;
    /* Handle `struct_extract(bb_param, _value)` directly as a loop/phi parameter. */
    if (vu && vu->def && vu->def->op == IR_STRUCT_EXTRACT_OP &&
        vu->def->operand_count == 1 && !vu->def->operands[0]->def &&
        vu->def->operands[0]->block) {
        const IrValue *bp = vu->def->operands[0];
        if (bp->id < vcap && vis_val[bp->id]) return true;
        w = bp;
    }
    if (w->def) {
        const IrInst *d = w->def;
        if (d->op == IR_BUILTIN_OP && d->operand_count == 2 &&
            sv_same_cstr(d->at.text, "add_Int64")) {
            uint64_t c = 0;
            bool c1 = get_int_lit(d->operands[1], &c);
            bool c0 = !c1 && get_int_lit(d->operands[0], &c);
            if ((c1 || c0) && c <= 16u) {
                const IrValue *base = c1 ? d->operands[0] : d->operands[1];
                if (!dobce_is_nonneg_rec(f, dom, at_bb, base, limit, vis_val, vcap,
                                         needs_lim_ovf, depth + 1u))
                    return false;
                if (c == 1u && dobce_is_dom_slt_limit(f, dom, at_bb, base, limit))
                    return true;
                if (dobce_is_dom_slt_limit(f, dom, at_bb, w, limit)) {
                    *needs_lim_ovf = true;
                    return true;
                }
                return false;
            }
            /* General `base + delta` where `delta` is proven in [0, 67] or `base + delta < limit`. */
            if (dobce_is_dom_slt_limit(f, dom, at_bb, w, limit)) {
                vis_val[w->id] = true;
                bool ok = dobce_is_nonneg_rec(f, dom, at_bb, d->operands[0], limit,
                                              vis_val, vcap, needs_lim_ovf, depth + 1u) &&
                          dobce_is_nonneg_rec(f, dom, at_bb, d->operands[1], limit,
                                              vis_val, vcap, needs_lim_ovf, depth + 1u);
                vis_val[w->id] = false;
                if (ok) *needs_lim_ovf = true;
                return ok;
            }
            return false;
        }
        return false;
    }
    /* Block parameter: verify every incoming predecessor argument is non-negative. */
    IrBlock *pb_blk = w->block;
    if (!pb_blk || !pb_blk->preds.count) return false;
    uint32_t pidx = UINT32_MAX;
    for (uint32_t k = 0; k < pb_blk->params.count; k++) {
        if (pb_blk->params.items[k] == w) { pidx = k; break; }
    }
    if (pidx == UINT32_MAX) return false;
    /* Also handle wrapped Swift.Int block parameter (`w` is the `struct_extract`). */
    const IrValue *raw_param = w;
    vis_val[w->id] = true;
    for (uint32_t p = 0; p < pb_blk->preds.count; p++) {
        const IrBlock *pred = pb_blk->preds.items[p];
        const IrInst *pt = pred ? pred->last : NULL;
        if (!pt) { vis_val[w->id] = false; return false; }
        for (uint32_t s = 0; s < pt->at.succ_count; s++) {
            if (pt->at.succs[s].block != pb_blk) continue;
            if (pt->at.succs[s].count <= pidx) { vis_val[w->id] = false; return false; }
            const IrValue *arg = pt->operands[pt->at.succs[s].first + pidx];
            if (strip_int_wrap((IrValue *)arg) == raw_param) continue;
            if (!dobce_is_nonneg_rec(f, dom, pred, arg, limit, vis_val, vcap,
                                     needs_lim_ovf, depth + 1u)) {
                vis_val[w->id] = false;
                return false;
            }
        }
    }
    vis_val[w->id] = false;
    return true;
}

/* True if `st_bb` is dominated by `cmp_slt_Int64(load(slot), limit)` with no
 * store to `slot` between the check load and `st` (same-block or sole-pred). */
static bool dobce_is_store_dom_slt_slot(const IrFunc *f, const IrDom *dom,
                                        const IrInst *st, const IrValue *slot,
                                        const IrValue *limit) {
    const IrValue *lw = strip_int_wrap((IrValue *)limit);
    for (uint32_t bi = 0; bi < f->blocks.count; bi++) {
        const IrBlock *gb = f->blocks.items[bi];
        const IrInst *gt = gb ? gb->last : NULL;
        if (!gt || gt->op != IR_COND_BR_OP || gt->at.succ_count != 2) continue;
        const IrValue *gc = gt->operands[0];
        if (!gc || !gc->def || gc->def->op != IR_BUILTIN_OP || gc->def->operand_count != 2)
            continue;
        bool is_slt = sv_same_cstr(gc->def->at.text, "cmp_slt_Int64");
        bool is_sge = !is_slt && sv_same_cstr(gc->def->at.text, "cmp_sge_Int64");
        if (!is_slt && !is_sge) continue;
        if (!same_int_val(strip_int_wrap(gc->def->operands[1]), lw)) continue;
        const IrValue *gl = strip_int_wrap(gc->def->operands[0]);
        if (!is_load_of_slot(gl, slot)) continue;
        const IrBlock *ok_bb = is_slt ? gt->at.succs[0].block : gt->at.succs[1].block;
        if (!ok_bb || !dobce_is_sole_pred(gb, ok_bb) || !ir_dominates(dom, ok_bb, st->block))
            continue;
        /* Verify `st` is guarded without an earlier store to `slot` in `st->block`
         * or in `gb` after `gl`. For `i_slot` updated only at `st` inside the
         * dominated loop, check same-block and `gb` tails conservatively. */
        bool bad = false;
        if (gl->def && gl->def->block == gb) {
            for (const IrInst *it = gl->def->next; it; it = it->next) {
                if (it->op == IR_STORE_OP && it->operand_count == 2 &&
                    unwrap_slot_root(it->operands[1]) == slot) { bad = true; break; }
            }
        }
        for (const IrInst *it = st->block->first; it && it != st && !bad; it = it->next) {
            if (it->op == IR_STORE_OP && it->operand_count == 2 &&
                unwrap_slot_root(it->operands[1]) == slot) { bad = true; break; }
        }
        if (!bad) return true;
    }
    return false;
}

/* True if non-escaping local slot `slot` is always >= 0 (initialized to
 * non-negative constants and only incremented by +1 under `slot < limit`). */
static bool dobce_is_nonneg_slot(const IrFunc *f, const IrDom *dom,
                                 const IrBlock *at_bb, const IrValue *slot,
                                 const IrValue *limit) {
    if (!slot || !slot->def || slot->def->op != IR_ALLOC_STACK_OP || !slot->def->block)
        return false;
    if (!ir_dominates(dom, slot->def->block, at_bb)) return false;
    bool saw_init = false;
    for (uint32_t bi = 0; bi < f->blocks.count; bi++) {
        const IrBlock *bb = f->blocks.items[bi];
        for (const IrInst *ci = bb->first; ci; ci = ci->next) {
            bool uses = false;
            for (uint32_t o = 0; o < ci->operand_count; o++) {
                if (ci->operands[o] == slot ||
                    (ci->operands[o] && unwrap_slot_root(ci->operands[o]) == slot)) {
                    uses = true;
                    break;
                }
            }
            if (!uses) continue;
            if (ci->op == IR_LOAD_OP || ci->op == IR_BEGIN_ACCESS_OP ||
                ci->op == IR_END_ACCESS_OP || ci->op == IR_DEALLOC_STACK_OP ||
                ci->op == IR_DEBUG_VALUE_OP || ci->op == IR_FIX_LIFETIME_OP) {
                continue;
            }
            if (ci->op == IR_APPLY_OP && ci->operand_count >= 2 &&
                ci->operands[0] && ci->operands[0]->def &&
                ci->operands[0]->def->op == IR_FUNCTION_REF_OP &&
                ci->operands[0]->def->at.func) {
                bool ro_ok = true;
                for (uint32_t o = 1; o < ci->operand_count; o++) {
                    if (unwrap_slot_root(ci->operands[o]) == slot &&
                        !is_callee_param_readonly(ci->operands[0]->def->at.func, o - 1u)) {
                        ro_ok = false;
                        break;
                    }
                }
                if (ro_ok) continue;
            }
            if (ci->op == IR_STORE_OP && ci->operand_count == 2 &&
                unwrap_slot_root(ci->operands[1]) == slot) {
                const IrValue *sv = strip_int_wrap((IrValue *)dobce_unwrap_local_load(ci->operands[0]));
                if (sv && sv->def && sv->def->op == IR_STRUCT_OP && sv->def->operand_count == 1)
                    sv = sv->def->operands[0];
                uint64_t lit = 0;
                if (get_int_lit(sv, &lit)) {
                    if (lit > (uint64_t)INT64_MAX) return false;
                    saw_init = true;
                    continue;
                }
                const IrValue *sb = NULL;
                int64_t sk = 0;
                if (dobce_match_add_const(sv, &sb, &sk, NULL) && sk == 1 &&
                    sb && sb->def && sb->def->op == IR_LOAD_OP &&
                    unwrap_slot_root(sb->def->operands[0]) == slot &&
                    (dobce_is_dom_slt_limit(f, dom, bb, sb, limit) ||
                     dobce_is_store_dom_slt_slot(f, dom, ci, slot, limit))) {
                    continue;
                }
                return false;
            }
            return false;
        }
    }
    return saw_init;
}

/* Variant for a Swift.Int wrapped param (`struct_extract(bb_param, _value)`). */
static bool dobce_is_nonneg(const IrFunc *f, const IrDom *dom,
                            const IrBlock *at_bb, const IrValue *v,
                            const IrValue *limit, Arena *arena,
                            bool *needs_lim_ovf) {
    uint32_t vcap = f->value_count ? f->value_count : 1;
    bool *vis = ONE_NEW_N(arena, bool, vcap);
    const IrValue *w = strip_int_wrap((IrValue *)v);
    if (!w) return false;
    if (w->def && w->def->op == IR_LOAD_OP && w->def->operand_count == 1) {
        const IrValue *slot = unwrap_slot_root(w->def->operands[0]);
        if (dobce_is_nonneg_slot(f, dom, at_bb, slot, limit)) return true;
    }
    /* If `w` is a `struct_extract` of a `Swift.Int` block param `bp`, check `bp`'s preds directly. */
    if (v && v->def && v->def->op == IR_STRUCT_EXTRACT_OP &&
        v->def->operand_count == 1 && !v->def->operands[0]->def &&
        v->def->operands[0]->block) {
        const IrValue *bp = v->def->operands[0];
        IrBlock *pb_blk = bp->block;
        uint32_t pidx = UINT32_MAX;
        for (uint32_t k = 0; k < pb_blk->params.count; k++) {
            if (pb_blk->params.items[k] == bp) { pidx = k; break; }
        }
        if (pidx != UINT32_MAX && pb_blk->preds.count > 0 && bp->id < vcap) {
            vis[w->id < vcap ? w->id : 0] = true;
            vis[bp->id] = true;
            bool ok = true;
            for (uint32_t p = 0; p < pb_blk->preds.count && ok; p++) {
                const IrBlock *pred = pb_blk->preds.items[p];
                const IrInst *pt = pred ? pred->last : NULL;
                if (!pt) { ok = false; break; }
                for (uint32_t s = 0; s < pt->at.succ_count && ok; s++) {
                    if (pt->at.succs[s].block != pb_blk) continue;
                    if (pt->at.succs[s].count <= pidx) { ok = false; break; }
                    const IrValue *arg = pt->operands[pt->at.succs[s].first + pidx];
                    const IrValue *aw = strip_int_wrap((IrValue *)arg);
                    if (aw == w || aw == bp) continue;
                    if (!dobce_is_nonneg_rec(f, dom, pred, arg, limit, vis, vcap,
                                             needs_lim_ovf, 1u)) {
                        ok = false;
                    }
                }
            }
            if (ok) return true;
            memset(vis, 0, vcap * sizeof(bool));
        }
    }
    return dobce_is_nonneg_rec(f, dom, at_bb, v, limit, vis, vcap, needs_lim_ovf, 0u);
}

/* Match `val <= limit` when `val` is a Swift.Int block param `bp` whose loop
 * initializes from `< limit` (or `<= limit`) and advances only by `+1` while `< limit`. */
static bool dobce_is_val_le_limit(const IrFunc *f, const IrDom *dom,
                                  const IrValue *val, const IrValue *limit,
                                  bool *needs_lim_ovf) {
    const IrValue *vw = strip_int_wrap((IrValue *)val);
    const IrValue *lw = strip_int_wrap((IrValue *)limit);
    if (!vw || !lw) return false;
    if (vw == lw) return true;
    const IrValue *bp = NULL;
    if (!vw->def && vw->block) {
        bp = vw;
    } else if (val && val->def && val->def->op == IR_STRUCT_EXTRACT_OP &&
               val->def->operand_count == 1 && !val->def->operands[0]->def &&
               val->def->operands[0]->block) {
        bp = val->def->operands[0];
    }
    if (!bp || !bp->block || !bp->block->preds.count) return false;
    IrBlock *hdr = bp->block;
    uint32_t pidx = UINT32_MAX;
    for (uint32_t k = 0; k < hdr->params.count; k++) {
        if (hdr->params.items[k] == bp) { pidx = k; break; }
    }
    if (pidx == UINT32_MAX) return false;
    for (uint32_t p = 0; p < hdr->preds.count; p++) {
        const IrBlock *pred = hdr->preds.items[p];
        const IrInst *pt = pred ? pred->last : NULL;
        if (!pt) return false;
        for (uint32_t s = 0; s < pt->at.succ_count; s++) {
            if (pt->at.succs[s].block != hdr) continue;
            if (pt->at.succs[s].count <= pidx) return false;
            const IrValue *arg = pt->operands[pt->at.succs[s].first + pidx];
            const IrValue *aw = strip_int_wrap((IrValue *)arg);
            if (aw == vw || aw == bp) continue;
            if (dobce_is_dom_slt_limit(f, dom, pred, aw, lw)) continue;
            const IrValue *ab = NULL;
            int64_t ak = 0;
            if (dobce_match_add_const(aw, &ab, &ak, NULL) && ak == 1 &&
                dobce_is_dom_slt_limit(f, dom, pred, ab, lw)) {
                (void)needs_lim_ovf;
                continue;
            }
            if (dobce_match_add_const(aw, &ab, &ak, NULL) && ak == 1 &&
                (ab == vw || ab == bp) &&
                dobce_is_dom_slt_limit(f, dom, pred, vw, lw)) {
                continue;
            }
            return false;
        }
    }
    return true;
}

/* Eliminate `cond_br cmp_uge_Int64(idx, hb_count), slow_bb, fast_bb` when:
 *   1. `slow_bb` guards `ptrtoint_Int64(base_rp) != 0` with `cond_fail`,
 *   2. Either `idx` is dominated by `cmp_slt_Int64(idx, limit)` with `idx >= 0`
 *      (including `i + K` for small constant `0 <= K <= 16`), OR `idx` is
 *      dominated by `cmp_slt_Int64(idx, end)` with `idx >= 0` and `end <= limit`,
 *   3. `base_rp != 0 && limit <= hb_count` is already proven by a dominating
 *      preheader guard -> fold directly to `br fast_bb`!
 *      Otherwise if `(base_rp, hb_count)` are block params of a dominating join
 *      block `join_bb` where `limit` is available -> hoist one loop-invariant
 *      `not_fast` flag into `join_bb` and branch on it (removing per-iteration
 *      count reload, offset recompute, and bounds compare). */
static bool elim_dominated_offset_bounds_checks(IrModule *m, IrFunc *f, Arena *arena) {
    if (!m->cx || !m->cx->options || m->cx->options->optimize != ONE_LEVEL_SPEED) return false;
    if (f->blocks.count < 3) return false;
    const Ty *i1_ty = ty_builtin(m->cx, "Int1");
    const Ty *i64_ty = ty_builtin(m->cx, "Int64");
    if (!i1_ty || !i64_ty) return false;

    ir_preds(f);
    IrDom *dom = ir_dom(f, arena);
    if (!dom) return false;

    /* Find dominating blocks that define `cmp_slt_Int64(x, limit)` bounds. */
    bool changed = false;
    for (uint32_t bi = 0; bi < f->blocks.count; bi++) {
        IrBlock *bb = f->blocks.items[bi];
        IrInst *bt = bb ? bb->last : NULL;
        if (!bt || bt->op != IR_COND_BR_OP || bt->at.succ_count != 2) continue;
        if (bt->at.succs[0].count != 0 || bt->at.succs[1].count != 0) continue;
        IrValue *bc = bt->operands[0];
        if (!bc || !bc->def || bc->def->op != IR_BUILTIN_OP ||
            !sv_same_cstr(bc->def->at.text, "cmp_uge_Int64") || bc->def->operand_count != 2)
            continue;
        IrValue *idx = bc->def->operands[0];
        IrValue *hb_count = bc->def->operands[1];
        if (!is_builtin_i64(hb_count->ty)) continue;
        IrBlock *slow_bb = bt->at.succs[0].block;
        IrBlock *fast_bb = bt->at.succs[1].block;
        if (!slow_bb || !fast_bb || slow_bb == fast_bb) continue;

        /* Find `cond_fail(cmp_ne_Int64(ptrtoint_Int64(base_rp), 0))` in `slow_bb`. */
        IrValue *base_rp = NULL;
        for (const IrInst *si = slow_bb->first; si; si = si->next) {
            if (si->op != IR_COND_FAIL_OP || si->operand_count != 1) continue;
            const IrValue *sc = si->operands[0];
            if (!sc || !sc->def || sc->def->op != IR_BUILTIN_OP ||
                !sv_same_cstr(sc->def->at.text, "cmp_ne_Int64") || sc->def->operand_count != 2)
                continue;
            for (int side = 0; side < 2; side++) {
                const IrValue *pa = sc->def->operands[side];
                uint64_t z = 1;
                if (!get_int_lit(sc->def->operands[1 - side], &z) || z != 0) continue;
                if (pa && pa->def && pa->def->op == IR_BUILTIN_OP &&
                    sv_same_cstr(pa->def->at.text, "ptrtoint_Int64") &&
                    pa->def->operand_count == 1) {
                    IrValue *cand = pa->def->operands[0];
                    IrBlock *cbb = value_def_bb(cand);
                    if (cbb && ir_dominates(dom, cbb, bb)) {
                        base_rp = cand;
                        break;
                    }
                }
            }
            if (base_rp) break;
        }
        if (!base_rp) continue;

        const IrValue *idx_base = NULL;
        int64_t idx_k = 0;
        bool is_add = false;
        if (!dobce_match_add_const(idx, &idx_base, &idx_k, &is_add)) continue;

        /* Find a dominating `cmp_slt_Int64(idx, end)` (or `cmp_slt_Int64(idx_base + idx_k, end)`). */
        const IrValue *limit = NULL;
        bool need_ovf_guard = false;
        int64_t ovf_margin = idx_k;
        for (uint32_t gi = 0; gi < f->blocks.count && !limit; gi++) {
            const IrBlock *gb = f->blocks.items[gi];
            const IrInst *gt = gb ? gb->last : NULL;
            if (!gt || gt->op != IR_COND_BR_OP || gt->at.succ_count != 2) continue;
            const IrValue *gc = gt->operands[0];
            if (!gc || !gc->def || gc->def->op != IR_BUILTIN_OP || gc->def->operand_count != 2)
                continue;
            bool is_slt = sv_same_cstr(gc->def->at.text, "cmp_slt_Int64");
            bool is_sge = !is_slt && sv_same_cstr(gc->def->at.text, "cmp_sge_Int64");
            if (!is_slt && !is_sge) continue;
            const IrBlock *ok_bb = is_slt ? gt->at.succs[0].block : gt->at.succs[1].block;
            if (!ok_bb || !dobce_is_sole_pred(gb, ok_bb) || !ir_dominates(dom, ok_bb, bb))
                continue;
            const IrValue *gl = strip_int_wrap(gc->def->operands[0]);
            const IrValue *gr = strip_int_wrap(gc->def->operands[1]);
            const IrValue *glb = NULL;
            int64_t glk = 0;
            if (!dobce_match_add_const(gl, &glb, &glk, NULL)) continue;
            if (glb != idx_base || glk != idx_k) continue;

            /* `idx < gr` dominates `bb`. Check `gr <= hb_count` (direct or via dominating param). */
            if (dobce_has_dom_preheader_guard(f, dom, bb, base_rp, hb_count, gr) ||
                same_int_val((IrValue *)gr, hb_count)) {
                limit = gr;
                break;
            }
            /* Also check `gr <= lim2` where `lim2` has the dominating preheader guard. */
            if (idx_k == 0) {
                for (uint32_t hi = 0; hi < f->blocks.count; hi++) {
                    const IrBlock *hb = f->blocks.items[hi];
                    if (!hb->last || hb->last->op != IR_COND_BR_OP || hb->last->at.succ_count != 2)
                        continue;
                    const IrValue *hc = hb->last->operands[0];
                    if (!hc || !hc->def || hc->def->op != IR_BUILTIN_OP ||
                        hc->def->operand_count != 2) continue;
                    if (!sv_same_cstr(hc->def->at.text, "cmp_slt_Int64")) continue;
                    const IrValue *cand_lim = strip_int_wrap(hc->def->operands[1]);
                    if (cand_lim != gr &&
                        dobce_is_val_le_limit(f, dom, gr, cand_lim, &need_ovf_guard)) {
                        if (dobce_has_dom_preheader_guard(f, dom, bb, base_rp, hb_count, cand_lim) ||
                            same_int_val((IrValue *)cand_lim, hb_count)) {
                            limit = cand_lim;
                            break;
                        }
                    }
                }
            }
        }
        if (!limit) continue;
        if (idx_k > 0) need_ovf_guard = true;
        if (idx_k == 1 && dobce_is_dom_slt_limit(f, dom, bb, idx_base, limit))
            need_ovf_guard = false;

        /* Prove `idx_base >= 0` strictly. */
        if (!dobce_is_nonneg(f, dom, bb, idx_base, limit, arena, &need_ovf_guard))
            continue;
        if (need_ovf_guard && ovf_margin < 2) ovf_margin = 2;

        /* Case 1: preheader already proved `base_rp != 0 && limit <= hb_count`
         * (and no signed overflow when `idx_k == 1` under `idx_base < limit`). */
        if (!need_ovf_guard &&
            dobce_has_dom_preheader_guard(f, dom, bb, base_rp, hb_count, limit)) {
            SrcLoc loc = bt->loc;
            const IrScope *sc = bt->scope;
            ir_remove(bt);
            IrB b = {.m = m, .f = f, .block = bb, .loc = loc, .scope = sc, .implicit = true};
            irb_br(&b, fast_bb, NULL, 0);
            changed = true;
        }
    }
    if (changed) ir_preds(f);
    return changed;
}

/* Deduplicate identical `pointer_to_address %rp to $*T` instructions within
 * each block so hoisted loop arrays share one base-pointer register instead of
 * burning a separate callee-saved register or stack spill per access site. */
static bool cse_same_block_ptr_to_addr(IrFunc *f, Arena *arena) {
    if (!f || !f->blocks.count || !f->value_count) return false;
    uint32_t vc = f->value_count;
    IrValue **by = NULL;
    InstVec to_rem = {0};
    for (uint32_t bi = 0; bi < f->blocks.count; bi++) {
        IrBlock *bb = f->blocks.items[bi];
        if (!bb) continue;
        IrInst *seen[32];
        uint32_t nseen = 0;
        for (IrInst *ci = bb->first; ci; ci = ci->next) {
            if (ci->op == IR_POINTER_TO_ADDRESS_OP && ci->operand_count == 1 &&
                ci->result_count == 1 && ci->operands[0] && ci->results[0]) {
                IrValue *dup = NULL;
                for (uint32_t k = 0; k < nseen; k++) {
                    if (seen[k]->operands[0] == ci->operands[0] &&
                        seen[k]->results[0]->ty == ci->results[0]->ty &&
                        seen[k]->results[0]->is_addr == ci->results[0]->is_addr &&
                        seen[k]->at.flags == ci->at.flags) {
                        dup = seen[k]->results[0];
                        break;
                    }
                }
                if (dup && ci->results[0]->id < vc) {
                    if (!by) by = ONE_NEW_N(arena, IrValue *, vc);
                    by[ci->results[0]->id] = dup;
                    *ONE_PUSH(arena, &to_rem) = ci;
                    continue;
                }
                if (nseen < 32u) seen[nseen++] = ci;
            }
        }
    }
    if (!to_rem.count || !by) return false;
    for (uint32_t bi = 0; bi < f->blocks.count; bi++) {
        for (IrInst *ci = f->blocks.items[bi]->first; ci; ci = ci->next) {
            for (uint32_t o = 0; o < ci->operand_count; o++) {
                IrValue *ov = ci->operands[o];
                if (ov && ov->id < vc && by[ov->id]) {
                    ov->uses--;
                    ci->operands[o] = by[ov->id];
                    by[ov->id]->uses++;
                }
            }
        }
    }
    for (uint32_t k = 0; k < to_rem.count; k++) ir_remove(to_rem.items[k]);
    return true;
}

static bool utf8_func_is_throw_free(const IrFunc *cf) {
    if (!cf || cf->is_declaration || cf->refused || !cf->blocks.count || cf->blocks.count > 16u)
        return false;
    if (cf->generics || cf->is_dynamic_replaceable || cf->context || cf->defers.count)
        return false;
    for (uint32_t b = 0; b < cf->blocks.count; b++) {
        for (const IrInst *i = cf->blocks.items[b]->first; i; i = i->next) {
            if (i->op == IR_THROW_OP || i->op == IR_TRY_APPLY_OP) return false;
            if (i->op == IR_APPLY_OP && i->operand_count >= 1 && i->operands[0] &&
                i->operands[0]->def && i->operands[0]->def->op == IR_FUNCTION_REF_OP &&
                i->operands[0]->def->at.func && i->operands[0]->def->at.func->sig &&
                i->operands[0]->def->at.func->sig->error && !(i->at.flags & IR_F_NOTHROW))
                return false;
        }
    }
    return true;
}

static const Dcl *utf8_swift_bool_field(OneCx *cx, const Ty *bool_ty) {
    if (!cx || !bool_ty || !ty_is(bool_ty, TY_NOMINAL)) return NULL;
    const Dcl *d = ty_decl(bool_ty);
    if (!d || d->kind != DCL_STRUCT || !d->parent ||
        !sv_same_cstr(d->parent->name, "Swift") || !sv_same_cstr(d->name, "Bool"))
        return NULL;
    DclList fields;
    if (!dcl_fields(cx, d, &fields) || fields.count != 1) return NULL;
    return fields.items[0];
}

/* Lowers late-exposed `Bool.&&` / `Bool.||` calls whose RHS is an on-stack
 * `partial_apply` of a direct, throw-free closure into a conditional branch
 * calling the closure directly. Avoids the stdlib `rethrows` wrapper and
 * indirect closure dispatch, exposing dead stack closures for cleanup. */
static bool lower_bool_short_circuit_thunk(IrModule *m, IrFunc *f, Arena *arena) {
    if (!m->cx || !m->cx->options || m->cx->options->optimize != ONE_LEVEL_SPEED) return false;
    if (f->blocks.count + 6u > 512u) return false;
    const Ty *i1_ty = ty_builtin(m->cx, "Int1");
    if (!i1_ty) return false;

    bool changed = false;
    for (uint32_t bi = 0; bi < f->blocks.count; bi++) {
        IrBlock *bb = f->blocks.items[bi];
        if (!bb || f->blocks.count + 6u > 512u) break;
        for (IrInst *call = bb->first; call; call = call->next) {
            if (call->op != IR_APPLY_OP || call->result_count != 1 ||
                (call->operand_count != 3 && call->operand_count != 4) || !call->next)
                continue;
            bool is_and = utf8_is_func_sym(call->operands[0], "$sSb2aaoiyS2b_SbyKXKtKFZ");
            bool is_or = !is_and && utf8_is_func_sym(call->operands[0], "$sSb2oooiyS2b_SbyKXKtKFZ");
            if (!is_and && !is_or) continue;

            IrValue *lhs = call->operands[1];
            IrValue *orig_res = call->results[0];
            if (!lhs || !orig_res || lhs->is_addr || orig_res->is_addr || lhs->ty != orig_res->ty)
                continue;
            const Dcl *bf = utf8_swift_bool_field(m->cx, lhs->ty);
            if (!bf) continue;

            /* Strip convert_escape_to_noescape / begin_borrow / copy_value wrappers. */
            IrValue *cv = call->operands[2];
            for (int step = 0; step < 4 && cv && cv->def; step++) {
                IrOp op = cv->def->op;
                if ((op == IR_CONVERT_ESCAPE_OP || op == IR_BEGIN_BORROW_OP ||
                     op == IR_MOVE_VALUE_OP) &&
                    cv->def->operand_count == 1) {
                    cv = cv->def->operands[0];
                    continue;
                }
                break;
            }
            if (!cv || !cv->def || cv->def->op != IR_PARTIAL_APPLY_OP) continue;
            IrInst *pa = cv->def;
            if (!(pa->at.flags & IR_F_ON_STACK) || pa->operand_count < 1) continue;
            IrValue *fref = pa->operands[0];
            if (!fref || !fref->def || fref->def->op != IR_FUNCTION_REF_OP ||
                !fref->def->at.func)
                continue;
            IrFunc *cf = fref->def->at.func;
            if (!utf8_func_is_throw_free(cf) || !cf->sig) continue;
            uint32_t cap_n = pa->operand_count - 1u;
            if (cf->sig->param_count != cap_n || cf->sig->result_count != 1) continue;
            if (cf->sig->results[0].ty != orig_res->ty ||
                cf->sig->results[0].conv != IR_OUT_TRIVIAL)
                continue;
            /* Verify all captured params match direct guaranteed/trivial conventions. */
            bool caps_ok = true;
            for (uint32_t k = 0; k < cap_n; k++) {
                IrConv cc = cf->sig->params[k].conv;
                IrValue *av = pa->operands[1 + k];
                if (!av || av->ty != cf->sig->params[k].ty) { caps_ok = false; break; }
                if (cc == IR_IN_TRIVIAL) {
                    if (av->is_addr || av->own != IR_NONE) { caps_ok = false; break; }
                } else if (cc == IR_IN_GUARANTEED) {
                    if (av->is_addr) { caps_ok = false; break; }
                } else {
                    caps_ok = false;
                    break;
                }
            }
            if (!caps_ok) continue;

            const Ty *bool_ty = orig_res->ty;
            IrB b = {.m = m, .f = f, .block = bb, .loc = call->loc,
                     .scope = call->scope, .implicit = true};
            IrBlock *cont_bb = utf8_split_block(&b, bb, call->next);
            IrBlock *rhs_bb = irb_block(&b);
            IrBlock *short_bb = irb_block(&b);
            utf8_place_after(f, bb, rhs_bb);
            utf8_place_after(f, rhs_bb, short_bb);
            utf8_place_after(f, short_bb, cont_bb);

            IrValue *res_param = irb_param(&b, cont_bb, bool_ty, false, IR_NONE);
            if (orig_res->id < f->value_count) {
                IrValue **by = ONE_NEW_N(arena, IrValue *, f->value_count);
                by[orig_res->id] = res_param;
                ir_replace_uses(f, by);
            }
            ir_remove(call);

            irb_at(&b, bb);
            IrValue *lhs_bit = irb_inst(&b, IR_STRUCT_EXTRACT_OP, &lhs, 1,
                                        &(IrAttrs){.decl = bf}, NULL, 0)->results[0];
            if (is_and) irb_cond_br(&b, lhs_bit, rhs_bb, short_bb);
            else irb_cond_br(&b, lhs_bit, short_bb, rhs_bb);

            irb_at(&b, rhs_bb);
            IrValue *nf = irb_inst(&b, IR_FUNCTION_REF_OP, NULL, 0,
                                   &(IrAttrs){.func = cf}, NULL, 0)->results[0];
            IrValue **cops = ONE_NEW_N(arena, IrValue *, 1u + cap_n);
            cops[0] = nf;
            for (uint32_t k = 0; k < cap_n; k++) cops[1u + k] = pa->operands[1u + k];
            IrAttrs cat = {0};
            if (cf->sig->error) cat.flags |= IR_F_NOTHROW;
            IrInst *dc = irb_inst(&b, IR_APPLY_OP, cops, 1u + cap_n, &cat, NULL, 0);
            if (dc && dc->result_count == 1) {
                irb_br(&b, cont_bb, &dc->results[0], 1);
            } else {
                irb_br(&b, cont_bb, &lhs, 1);
            }

            irb_at(&b, short_bb);
            IrValue *sc_bit = irb_int(&b, i1_ty, is_and ? 0 : 1);
            IrValue *sc_bool = irb_inst(&b, IR_STRUCT_OP, &sc_bit, 1,
                                        &(IrAttrs){.ty = bool_ty}, NULL, 0)->results[0];
            irb_br(&b, cont_bb, &sc_bool, 1);

            changed = true;
            break;
        }
    }
    if (changed) ir_preds(f);
    return changed;
}

bool ir_opt_utf8_late_pass(IrModule *m, IrFunc *f, Arena *arena) {
    if (!m || !f || f->is_declaration || f->refused || f->stage != IR_CANONICAL) return false;
    if (!f->blocks.count || !f->value_count) return false;
    if (f->sig && (f->sig->coro != IR_CORO_NONE || f->sig->async)) return false;

    bool changed = false;
    changed |= lower_narrow_int_calls(m, f, arena);
    changed |= lower_struct_field_array_reads(m, f, arena);
    changed |= hoist_invariant_struct_array_checks(m, f, arena);
    changed |= hoist_invariant_param_array_checks(m, f, arena);
    changed |= elim_guarded_struct_cursor_oob(m, f, arena);
    changed |= elim_dominated_offset_bounds_checks(m, f, arena);
    changed |= cse_same_block_ptr_to_addr(f, arena);
    changed |= presize_loop_appended_arrays(m, f, arena);
    changed |= lower_bool_short_circuit_thunk(m, f, arena);
    changed |= ir_opt_utf8_split(m, f, arena);
    changed |= lower_substring_utf8_count(m, f, arena);
    changed |= lower_string_utf8_for_loops(m, f, arena);
    changed |= lower_array_for_loops(m, f, arena);
    changed |= lower_string_decoding_utf8(m, f, arena);
    changed |= lower_default_string_interp(m, f, arena);
    changed |= lower_dict_string_default_modify(m, f, arena);
    changed |= lower_array_modify_rmw(m, f, arena);
    changed |= simplify_inverted_cond_br(f);
    return changed;
}

bool ir_opt_utf8_pass(IrModule *m, IrFunc *f, Arena *arena) {
    if (!m || !f || f->is_declaration || f->refused || f->stage != IR_CANONICAL) return false;
    if (!f->blocks.count || !f->value_count) return false;
    if (f->sig && (f->sig->coro != IR_CORO_NONE || f->sig->async)) return false;

    bool changed = false;
    changed |= lower_narrow_int_calls(m, f, arena);
    changed |= inline_nothrow_small_calls(m, f, arena);
    changed |= lower_narrow_int_calls(m, f, arena);
    changed |= lower_string_utf8_for_loops(m, f, arena);
    changed |= lower_array_for_loops(m, f, arena);
    changed |= lower_array_modify_rmw(m, f, arena);
    changed |= cleanup_dead_stack_closures(m, f, arena);
    changed |= ir_opt_thread_bool_joins(m, f);
    changed |= simplify_inverted_cond_br(f);
    changed |= eliminate_loop_bounds_checks(m, f, arena);
    return changed;
}
