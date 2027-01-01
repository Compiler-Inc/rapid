#define _POSIX_C_SOURCE 200809L

#include "typecheck_image.h"

/* What a call applies to when it is not simply a named function, and the
 * parts of a call that no overload got to check. */

typedef struct Unvisited {
    TcContext *ctx;
    const AstExpr *parent;
} Unvisited;

static bool visit_part(void *data, const AstExpr *e) {
    Unvisited *u = data;
    if (e == u->parent) return true;
    const TcExprMapSlot *slot = tc_expr_slot(u->ctx, e);
    if (slot && slot->val) return false;
    if (u->parent->kind == EXPR_CALL && e == u->parent->as.call.callee) {
        /* A member or a shorthand means nothing without its call. */
        if (e->kind == EXPR_MEMBER) return true;
        if (e->kind == EXPR_IMPLICIT_MEMBER) return false;
    }
    (void)tc_check_expr(u->ctx, e, tc_mk_error(u->ctx), false);
    return false;
}

/* An expression can turn out to have no known type before all its parts
 * were checked, or after they were only tried. Check each of those once
 * with no context. Nothing is reported, for the context is what is missing. */
void tc_check_unvisited(TcContext *ctx, const AstExpr *expr) {
    switch (expr->kind) {
        case EXPR_CALL:
            /* A function named by its labels has no values. */
            if (expr->as.call.arg_count && !expr->as.call.args[0].value) return;
            break;
        case EXPR_SUBSCRIPT: case EXPR_ARRAY: case EXPR_DICT: case EXPR_TUPLE: case EXPR_BINARY:
        case EXPR_PREFIX: case EXPR_POSTFIX: case EXPR_TERNARY: case EXPR_STRING_INTERP: break;
        default: return;
    }
    Unvisited u = {ctx, expr};
    TcWalker w = {.data = &u, .enter_expr = visit_part};
    bool muted = ctx->muted;
    uint32_t first = ctx->deferred_count;
    ctx->muted = true;
    tc_walk_expr(&w, expr);
    tc_finish_literals(ctx, first);
    ctx->muted = muted;
}

/* When calling a C struct's function-pointer field directly (`api.fn(ptr)`),
 * preserve its header declaration id so C pointer interop rules match direct C calls.
 * Saved locals, parameters, and Swift-declared properties do not qualify. */
static uint32_t c_field_owner(TcContext *ctx, const AstExpr *call, uint32_t *out_image_id) {
    *out_image_id = 0;
    if (!call || call->kind != EXPR_CALL) return TC_NO_INDEX;
    const AstExpr *callee = call->as.call.callee;
    while (callee) {
        callee = tc_unwrap_parens(callee);
        if (callee->kind == EXPR_FORCE_UNWRAP || callee->kind == EXPR_OPTIONAL_CHAIN)
            callee = callee->as.unary.inner;
        else break;
    }
    if (!callee || callee->kind != EXPR_MEMBER) return TC_NO_INDEX;
    const AstExpr *base = tc_unwrap_parens(callee->as.member.base);
    const TcExprMapSlot *bslot = tc_expr_slot(ctx, base);
    if (!bslot || !bslot->val) {
        while (base && (base->kind == EXPR_FORCE_UNWRAP || base->kind == EXPR_OPTIONAL_CHAIN))
            base = tc_unwrap_parens(base->as.unary.inner);
        bslot = base ? tc_expr_slot(ctx, base) : NULL;
    }
    if (!bslot || !bslot->val) return TC_NO_INDEX;
    TcType *bty = tc_unwrap_alias(ctx, tc_resolve(ctx, bslot->val));
    if (bty->kind == TC_TY_OPTIONAL) bty = tc_unwrap_alias(ctx, tc_resolve(ctx, bty->as.inner));
    const bool want_static = bty->kind == TC_TY_METATYPE;
    if (want_static) bty = tc_unwrap_alias(ctx, tc_resolve(ctx, bty->as.inner));
    uint32_t tid = tc_get_type_def_for_type(ctx, bty);
    if (tid == TC_NO_INDEX || tid >= ctx->typedef_count) return TC_NO_INDEX;
    if (ctx->opts.image) {
        SdkDeclId tid_id = tc_image_id(ctx, tid);
        SdkDecl td_decl;
        if (tid_id && sdk_decl(ctx->opts.image, tid_id, &td_decl) && (td_decl.flags & SDK_DECL_FROM_CLANG)) {
            const TcImageMembers *ms = tc_image_members(ctx, tid, callee->as.member.member.name);
            for (uint32_t i = 0; ms && i < ms->count; ++i) {
                const TcMemberDef *m = ms->items[i];
                SdkDecl md;
                if ((m->kind == TC_MEM_VAR || m->kind == TC_MEM_LET) && m->is_static == want_static && m->image_id &&
                    sdk_decl(ctx->opts.image, m->image_id, &md) && (md.flags & SDK_DECL_FROM_CLANG)) {
                    *out_image_id = m->image_id;
                    return TC_NO_INDEX;
                }
            }
            return TC_NO_INDEX;
        }
    }
    const TcModule *tmod = tc_module_of_file(ctx, ctx->typedefs[tid].file);
    if (!tmod || !tmod->source.from_c) return TC_NO_INDEX;
    uint32_t nm = 0;
    TcMemberDef *ms = tc_all_members(ctx, tid, callee->as.member.member.name, want_static, !want_static, &nm);
    for (uint32_t i = 0; i < nm; ++i) {
        const TcMemberDef *m = &ms[i];
        const TcModule *mmod = tc_module_of_file(ctx, m->file);
        if ((m->kind == TC_MEM_VAR || m->kind == TC_MEM_LET) && m->is_static == want_static &&
            mmod && mmod->source.from_c)
            return tid;
    }
    return TC_NO_INDEX;
}

static TcSpecCand function_candidate(TcContext *ctx, const char *name, TcType *fn, TcDeclRef ref) {
    TcSpecCand c = {.debug_name = name, .ref = ref, .is_value = true, .param_count = fn->as.func.param_count,
                    .ret_type = fn->as.func.ret, .is_throws = fn->as.func.is_throws,
                    .owner_type_idx = TC_NO_INDEX};
    tc_call_function_value(&c, fn);
    c.ref.is_throws = fn->as.func.is_throws;
    c.ref.is_async = fn->as.func.is_async;
    c.params = tc_alloc_params(ctx, c.param_count);
    for (uint32_t i = 0; i < c.param_count; ++i) {
        const TcFuncParam *p = &fn->as.func.params[i];
        c.params[i] = (TcFuncParamInfo){.label = sv_from_cstr("_"), .type = p->type,
                                        .is_inout = p->is_inout, .is_variadic = p->is_variadic,
                                        .facts = p->facts};
    }
    return c;
}

static AstExpr *make_label_string(TcContext *ctx, StrView label, SrcLoc loc) {
    size_t extra = 2;
    for (size_t i = 0; i < label.len; ++i)
        if (label.ptr[i] == '"' || label.ptr[i] == '\\') ++extra;
    char *buf = ARENA_ALLOC_N(&ctx->arena, char, label.len + extra + 1);
    size_t k = 0;
    buf[k++] = '"';
    for (size_t i = 0; i < label.len; ++i) {
        if (label.ptr[i] == '"' || label.ptr[i] == '\\') buf[k++] = '\\';
        buf[k++] = label.ptr[i];
    }
    buf[k++] = '"';
    buf[k] = '\0';
    AstExpr *s = ARENA_ALLOC(&ctx->arena, AstExpr);
    *s = (AstExpr){.kind = EXPR_STRING, .loc = loc, .as.lit = sv_make(buf, k)};
    return s;
}

/* `f(a, key: b)` passes an array, or pairs of labels and values, to the
 * method that makes a type dynamically callable. */
static TcType *call_dynamically(TcContext *ctx, const AstExpr *call, TcType *value, uint32_t tid,
                                TcType *expected, bool *handled) {
    const AstDecl *d = ctx->typedefs[tid].ast_decl;
    bool dynamic = false;
    for (uint32_t i = 0; d && i < d->attrs.count; ++i)
        dynamic |= sv_eq_cstr(d->attrs.items[i].name, "@dynamicCallable") ||
                   sv_eq_cstr(d->attrs.items[i].name, "dynamicCallable");
    *handled = false;
    if (!dynamic) return NULL;
    const uint32_t na = call->as.call.arg_count, nt = call->as.call.trailer_count;
    bool labelled = false;
    for (uint32_t i = 0; i < na; ++i) labelled |= call->as.call.args[i].label.len != 0;
    for (uint32_t i = 0; i < nt; ++i) labelled |= call->as.call.trailers[i].label.len != 0;
    TcMemberDef ms[16];
    uint32_t n = tc_collect_members_rec(ctx, tid, sv_from_cstr("dynamicallyCall"), false, true, ms, 16, 0);
    const TcMemberDef *best = NULL;
    for (uint32_t i = 0; i < n; ++i) {
        if (ms[i].kind != TC_MEM_FUNC || ms[i].param_count != 1) continue;
        bool pairs = sv_eq_cstr(ms[i].params[0].label, "withKeywordArguments");
        if (!pairs && !sv_eq_cstr(ms[i].params[0].label, "withArguments")) continue;
        if (labelled && !pairs) continue;
        if (!best || !pairs) best = &ms[i];
    }
    if (!best) return NULL;
    *handled = true;
    const bool use_pairs = sv_eq_cstr(best->params[0].label, "withKeywordArguments");
    const uint32_t total = na + nt;
    AstExpr *lit = ARENA_ALLOC(&ctx->arena, AstExpr);
    if (use_pairs) {
        AstDictElem *elems = total ? ARENA_ALLOC_N(&ctx->arena, AstDictElem, total) : NULL;
        for (uint32_t i = 0; i < na; ++i) {
            elems[i].key = make_label_string(ctx, call->as.call.args[i].label, call->as.call.args[i].loc);
            elems[i].value = call->as.call.args[i].value;
        }
        for (uint32_t i = 0; i < nt; ++i) {
            AstExpr *cl = call->as.call.trailers[i].closure;
            elems[na + i].key = make_label_string(ctx, call->as.call.trailers[i].label, cl->loc);
            elems[na + i].value = cl;
        }
        *lit = (AstExpr){.kind = EXPR_DICT, .loc = call->loc, .as.dict = {.elems = elems, .elem_count = total}};
    } else {
        AstExpr **elems = total ? ARENA_ALLOC_N(&ctx->arena, AstExpr *, total) : NULL;
        for (uint32_t i = 0; i < na; ++i) elems[i] = call->as.call.args[i].value;
        for (uint32_t i = 0; i < nt; ++i) elems[na + i] = call->as.call.trailers[i].closure;
        *lit = (AstExpr){.kind = EXPR_ARRAY, .loc = call->loc, .as.array = {.elems = elems, .elem_count = total}};
    }
    AstCallArg *one = ARENA_ALLOC(&ctx->arena, AstCallArg);
    *one = (AstCallArg){.label = best->params[0].label, .value = lit, .loc = call->loc};
    TcSpecCand c = tc_member_to_cand(ctx, best, value, tid, "dynamicallyCall");
    TcType *result = tc_resolve_overload_call(ctx, "dynamicallyCall", &c, 1, one, 1, NULL, 0, expected, call->loc);
    if (!ctx->silent && result && result->kind != TC_TY_ERROR) {
        AstExpr *mut = (AstExpr *)(uintptr_t)call;
        mut->as.call.args = one;
        mut->as.call.arg_count = 1;
        mut->as.call.trailers = NULL;
        mut->as.call.trailer_count = 0;
    }
    return result;
}

/* Call a value: a function, a type, or an instance that has a method for
 * it. The callee was checked by the caller and has the declaration ref. */
TcType *tc_call_value(TcContext *ctx, const char *name, const AstExpr *call, TcType *callee,
                      TcDeclRef ref, TcType *expected) {
    const AstCallArg *args = call->as.call.args;
    uint32_t n = call->as.call.arg_count, nt = call->as.call.trailer_count;
    const AstTrailingClosure *trailers = call->as.call.trailers;
    TcType *value = tc_unwrap_alias(ctx, tc_resolve(ctx, tc_apply_body_eqs(ctx, tc_force_implicit(ctx, callee))));
    if (value->kind == TC_TY_ERROR) return tc_mk_error(ctx);
    if (value->kind == TC_TY_VAR && ctx->tvars[value->as.var.id].lit_kind == TC_LIT_NONE &&
        !ctx->tvars[value->as.var.id].constraint) return tc_mk_unknown(ctx);
    if (value->kind == TC_TY_FUNC) {
        TcSpecCand c = function_candidate(ctx, name, value, ref);
        c.owner_type_idx = c_field_owner(ctx, call, &c.image_id);
        /* `Type.method(x)(1, by: 2)`: the method that the first call gives keeps its labels for the second. */
        bool labelled = false;
        for (uint32_t i = 0; i < n; ++i) labelled |= args[i].label.len != 0;
        const AstExpr *first = ctx->opts.image && labelled ? tc_unwrap_parens(call->as.call.callee) : NULL;
        for (uint32_t i = 0; first && first->kind == EXPR_CALL && i < c.param_count; ++i)
            if (value->as.func.params[i].label.len) c.params[i].label = value->as.func.params[i].label;
        return tc_resolve_overload_call(ctx, name, &c, 1, args, n, trailers, nt, expected, call->loc);
    }
    bool makes = value->kind == TC_TY_METATYPE;
    TcType *owner = makes ? tc_unwrap_alias(ctx, tc_resolve(ctx, tc_apply_body_eqs(ctx, value->as.inner))) : value;
    uint32_t tid = tc_get_type_def_for_type(ctx, owner);
    if (tid != TC_NO_INDEX) {
        const char *method = makes ? "init" : "callAsFunction";
        uint32_t nm, nc = 0;
        TcMemberDef *ms = tc_all_members(ctx, tid, sv_from_cstr(method), makes, true, &nm);
        TcSpecCand *cands = TC_SCRATCH_N(ctx, TcSpecCand, nm);
        for (uint32_t i = 0; i < nm; ++i) {
            if (ms[i].kind != (makes ? TC_MEM_INIT : TC_MEM_FUNC)) continue;
            cands[nc] = tc_member_to_cand(ctx, &ms[i], owner, tid, method);
            if (makes) cands[nc].ret_type = tc_init_result(ctx, owner, ms[i].is_failable_init, ms[i].is_forced_init);
            ++nc;
        }
        bool handled = false;
        TcType *result = NULL;
        if (nc || makes) {
            result = tc_resolve_overload_call(ctx, method, cands, nc, args, n, trailers, nt, expected, call->loc);
            handled = true;
        } else {
            result = call_dynamically(ctx, call, value, tid, expected, &handled);
        }
        if (handled && !makes) {
            /* The callee is still the instance, not the method. */
            const AstExpr *written = call->as.call.callee;
            tc_set_expr_type(ctx, written, callee);
            if (ref.kind != TC_REF_NONE) tc_record_decl(ctx, written, ref);
        }
        if (handled) return result;
    }
    if (owner->kind == TC_TY_NOMINAL && tid != TC_NO_INDEX && !ctx->typedefs[tid].ast_decl &&
        tc_name_may_be_imported(ctx, sv_from_cstr("callAsFunction"))) return tc_mk_unknown(ctx);
    if (owner->kind == TC_TY_GEN_PARAM || owner->kind == TC_TY_VAR || tc_type_has_unknown(ctx, value, 0))
        return tc_mk_unknown(ctx);
    tc_diag_emit(ctx, TC_DIAG_ERROR, call->loc, "cannot call value of non-function type '%s'",
                 tc_ty_str(ctx, value));
    return tc_mk_error(ctx);
}

static bool takes_closure(TcContext *ctx, const TcSpecCand *c, uint32_t wanted) {
    for (uint32_t i = 0; i < c->param_count; ++i) {
        TcType *t = tc_unwrap_alias(ctx, tc_resolve(ctx, c->params[i].type));
        while (t->kind == TC_TY_OPTIONAL) t = tc_unwrap_alias(ctx, tc_resolve(ctx, t->as.inner));
        if (t->kind != TC_TY_FUNC && t->kind != TC_TY_GEN_PARAM && t->kind != TC_TY_VAR && t->kind != TC_TY_ERROR &&
            t->kind != TC_TY_ANY && !c->params[i].attrs) continue;
        if (c->params[i].is_variadic || !--wanted) return true;
    }
    return false;
}

/* `Columns(count: 2) { ... }` where no initializer takes the closure makes the
 * value first and then calls it. The tree says so from then on: a call of a call,
 * as if brackets were around the first. NULL when the initializer gets everything. */
TcType *tc_call_made_value(TcContext *ctx, const AstExpr *call, TcType *type, TcSpecCand *cands, uint32_t count,
                           TcType *expected) {
    uint32_t closures = call->as.call.trailer_count;
    uint32_t tid = closures && count ? tc_get_type_def_for_type(ctx, type) : TC_NO_INDEX;
    if (tid == TC_NO_INDEX) return NULL;
    for (uint32_t i = 0; i < count; ++i)
        if (takes_closure(ctx, &cands[i], closures)) return NULL;
    TcMemberDef method;
    if (!tc_collect_members_rec(ctx, tid, sv_from_cstr("callAsFunction"), false, true, &method, 1, 0) ||
        method.kind != TC_MEM_FUNC) return NULL;
    AstExpr *inner = ARENA_ALLOC(&ctx->arena, AstExpr), *outer = (AstExpr *)(uintptr_t)call;
    *inner = *call;
    inner->as.call.trailers = NULL;
    inner->as.call.trailer_count = 0;
    outer->as.call.callee = inner;
    outer->as.call.args = NULL;
    outer->as.call.arg_count = 0;
    return tc_check_expr(ctx, outer, expected, false);
}
