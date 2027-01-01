#define _POSIX_C_SOURCE 200809L

#include "typecheck_internal.h"

/* The declaration each expression refers to. Trials leave no record: only
 * the committed check of an expression names its declaration. */

const TcDeclRef *tc_expr_decl(const TcContext *ctx, const AstExpr *expr) {
    const TcExprMapSlot *slot = ctx && expr ? tc_expr_slot(ctx, expr) : NULL;
    return slot ? slot->decl : NULL;
}

/* Only the check knows which self a bare name belongs to. */
static void note_self(TcContext *ctx, const AstExpr *named, TcDeclRef *ref) {
    if (named->kind != EXPR_IDENT || !ctx->cur_self_type) return;
    ref->implicit_self = ref->kind == TC_REF_PROPERTY || ref->kind == TC_REF_METHOD || ref->kind == TC_REF_CASE;
    if (!ref->implicit_self) return;
    /* `extension Box where Element == Int`: self is a Box<Int>. */
    TcSubst known = {0};
    for (uint32_t i = 0; i < ctx->body_eq_count; ++i)
        tc_subst_add(&known, ctx->body_eqs[i].gen_id, tc_apply_body_eqs(ctx, ctx->body_eqs[i].replacement));
    ref->self_type = known.count ? tc_subst(ctx, ctx->cur_self_type, &known, 0) : ctx->cur_self_type;
}

void tc_record_decl(TcContext *ctx, const AstExpr *expr, TcDeclRef ref) {
    if (ctx->silent || !expr) return;
    note_self(ctx, expr->kind == EXPR_CALL && expr->as.call.callee ? expr->as.call.callee : expr, &ref);
    uint64_t h = (uint64_t)(uintptr_t)ref.declaration ^ (uint64_t)(uintptr_t)ref.library * 31u ^
                 (uint64_t)(uintptr_t)ref.binding * 127u ^ (uint64_t)(uintptr_t)ref.self_type * 8191u ^
                 (uint64_t)(uintptr_t)ref.name.ptr;
    h *= 0x9E3779B97F4A7C15u;
    const TcDeclRef **recent = &ctx->recent_refs[h >> 54], *kept = *recent;
    if (!kept || memcmp(kept, &ref, sizeof(ref))) {
        TcDeclRef *made = ARENA_ALLOC(&ctx->arena, TcDeclRef);
        memcpy(made, &ref, sizeof(ref));
        *recent = kept = made;
    }
    tc_ensure_expr_slot(ctx, expr)->decl = kept;
    tc_note_getter(ctx, kept);
}

static TcDeclOrigin origin_of(const AstDecl *declaration, uint32_t file, TcDeclOrigin library) {
    if (library == TC_ORIGIN_IMAGE) return library;
    if (declaration) return tc_is_imported(file) ? TC_ORIGIN_MODULE : TC_ORIGIN_SOURCE;
    return library != TC_ORIGIN_NONE ? library : TC_ORIGIN_BUILTIN;
}

TcDeclRef tc_member_ref(TcContext *ctx, const TcMemberDef *m) {
    static const TcDeclRefKind kinds[] = {
        [TC_MEM_VAR] = TC_REF_PROPERTY, [TC_MEM_LET] = TC_REF_PROPERTY, [TC_MEM_FUNC] = TC_REF_METHOD,
        [TC_MEM_INIT] = TC_REF_INIT, [TC_MEM_CASE] = TC_REF_CASE, [TC_MEM_SUBSCRIPT] = TC_REF_SUBSCRIPT};
    TcDeclRef ref = {.kind = kinds[m->kind], .origin = origin_of(m->ast_decl, m->file, m->origin),
                     .declaration = m->ast_decl, .library = m->library, .name = m->name,
                     .is_static = m->is_static, .is_mutating = m->is_mutating,
                     .is_throws = m->is_throws, .is_async = m->is_async,
                     .generic_count = m->gen_param_count, .is_settable = m->is_mutable};
    if (m->owner_type_idx < ctx->typedef_count) {
        ref.owner_type = m->owner_type_idx + 1u;
        ref.owner_module = ctx->typedefs[m->owner_type_idx].module;
        ref.owner_name = ctx->typedefs[m->owner_type_idx].name;
    }
    if (ref.origin == TC_ORIGIN_BUILTIN && !ctx->silent) tc_link_library_member(ctx, m, &ref);
    return ref;
}

TcDeclRef tc_symbol_ref(const TcSymbol *sym) {
    TcDeclRef ref = {.origin = origin_of(sym->ast_decl, sym->file, sym->origin), .declaration = sym->ast_decl,
                     .library = sym->library, .binding = sym, .name = sym->name,
                     .is_throws = sym->is_throws, .is_async = sym->is_async,
                     .generic_count = sym->gen_param_count, .is_settable = sym->is_mutable};
    ref.kind = sym->kind == TC_SYM_FUNC ? TC_REF_FUNC : sym->kind == TC_SYM_TYPE ? TC_REF_TYPE : TC_REF_VAR;
    /* A parameter or a name bound by a pattern has no declaration node. */
    if (sym->kind == TC_SYM_VAR && !sym->ast_decl && ref.origin == TC_ORIGIN_BUILTIN)
        ref.origin = TC_ORIGIN_SOURCE;
    return ref;
}

TcDeclRef tc_type_ref(const TcContext *ctx, uint32_t tid) {
    const TcTypeDef *td = &ctx->typedefs[tid];
    TcDeclOrigin library = td->is_from_rmod ? TC_ORIGIN_MODULE : td->is_from_sdk ? TC_ORIGIN_SDK : TC_ORIGIN_NONE;
    TcDeclRef ref = {.kind = TC_REF_TYPE, .origin = origin_of(td->ast_decl, td->file, library),
                     .declaration = td->ast_decl, .name = tc_last_name(td->name), .owner_module = td->module};
    if (ref.name.len < td->name.len) ref.owner_name = sv_make(td->name.ptr, td->name.len - ref.name.len - 1u);
    return ref;
}

TcDeclRef tc_named_ref(TcDeclRefKind kind, StrView name) {
    return (TcDeclRef){.kind = kind, .origin = TC_ORIGIN_BUILTIN, .name = name};
}

static void set_paren_types(TcContext *ctx, const AstExpr *outer, const AstExpr *inner, TcType *ty) {
    for (const AstExpr *e = outer; e && e != inner && e->kind == EXPR_TUPLE && e->as.tuple.elem_count == 1 &&
         !e->as.tuple.elems[0].label.len; e = e->as.tuple.elems[0].value) {
        tc_set_expr_type(ctx, e, ty);
    }
}

/* A committed call names its declaration on the call and on the callee.
 * The callee of an initializer call is the type. */
void tc_record_call_decl(TcContext *ctx, const AstExpr *expr, const TcSpecCand *cand,
                         TcType *const *params) {
    if (ctx->silent || !expr) return;
    TcDeclRef ref = cand->ref;
    if (ref.kind == TC_REF_NONE) ref = tc_named_ref(TC_REF_FUNC, sv_empty());
    if (cand->debug_name && !ref.name.len) ref.name = sv_from_cstr(arena_copy_cstr(&ctx->arena, cand->debug_name));
    tc_record_decl(ctx, expr, ref);
    if (expr->kind != EXPR_CALL || !expr->as.call.callee) return;
    const AstExpr *raw = expr->as.call.callee;
    const AstExpr *callee = tc_unwrap_parens(raw);
    const AstExpr *compound = NULL;
    const AstExpr *special = NULL;
    if (ctx->opts.language_mode == 5 && callee->kind == EXPR_SPECIALIZE &&
        (ref.kind == TC_REF_FUNC || ref.kind == TC_REF_METHOD ||
         (ref.kind == TC_REF_INIT && callee->as.specialize.base->kind == EXPR_MEMBER &&
          sv_eq_cstr(callee->as.specialize.base->as.member.member.name, "init")))) {
        special = callee;
        callee = special->as.specialize.base;
    }
    if (callee->kind == EXPR_CALL && callee->as.call.arg_count && !callee->as.call.args[0].value) {
        compound = callee;
        callee = tc_unwrap_parens(compound->as.call.callee);
    }
    if (callee->kind != EXPR_IDENT && callee->kind != EXPR_MEMBER && callee->kind != EXPR_IMPLICIT_MEMBER) return;
    StrView written = callee->kind == EXPR_MEMBER ? callee->as.member.member.name : callee->as.ident.name;
    if (special && !sv_eq(written, ref.name)) return;
    bool names_init = sv_eq_cstr(written, "init");
    if (cand->is_init && !names_init && !compound) {
        TcType *made = tc_unwrap_alias(ctx, tc_resolve(ctx, cand->inst_ret));
        if (cand->is_failable_init && made->kind == TC_TY_OPTIONAL) made = tc_unwrap_alias(ctx, tc_resolve(ctx, made->as.inner));
        uint32_t tid = tc_get_type_def_for_type(ctx, made);
        TcType *meta = tc_mk_meta(ctx, made);
        tc_set_expr_type(ctx, callee, meta);
        set_paren_types(ctx, raw, callee, meta);
        if (tid != TC_NO_INDEX) tc_record_decl(ctx, callee, tc_type_ref(ctx, tid));
        else tc_record_decl(ctx, callee, tc_named_ref(TC_REF_TYPE, ref.name));
        return;
    }
    TcFuncParam *fps = cand->param_count ? ARENA_ALLOC_N(&ctx->arena, TcFuncParam, cand->param_count) : NULL;
    for (uint32_t i = 0; i < cand->param_count; ++i)
        fps[i] = (TcFuncParam){.label = cand->params[i].label, .type = params[i],
                               .has_default = cand->params[i].has_default, .is_inout = cand->params[i].is_inout,
                               .is_variadic = cand->params[i].is_variadic, .facts = cand->params[i].facts};
    TcType *fn = tc_mk_func(ctx, fps, cand->param_count, cand->inst_ret, cand->is_throws, ref.is_async);
    if (cand->callee && cand->callee->kind == TC_TY_FUNC) {
        /* Where a function value runs is a part of its type. */
        fn->as.func.is_main_actor = cand->callee->as.func.is_main_actor;
        fn->as.func.global_actor = cand->callee->as.func.global_actor;
        fn->as.func.is_isolated_any = cand->callee->as.func.is_isolated_any;
        fn->as.func.is_caller_isolated = cand->callee->as.func.is_caller_isolated;
        fn->as.func.is_sendable = cand->callee->as.func.is_sendable;
        fn->as.func.is_escaping = cand->callee->as.func.is_escaping;
    }
    tc_set_expr_type(ctx, callee, fn);
    tc_record_decl(ctx, callee, ref);
    if (special) {
        tc_diag_emit(ctx, TC_DIAG_WARNING, special->loc, "cannot explicitly specialize a generic function");
        tc_set_expr_type(ctx, special, fn);
        tc_record_decl(ctx, special, ref);
    }
    if (compound) {
        set_paren_types(ctx, compound->as.call.callee, callee, fn);
        tc_set_expr_type(ctx, compound, fn);
        tc_record_decl(ctx, compound, ref);
        set_paren_types(ctx, raw, compound, fn);
    } else {
        set_paren_types(ctx, raw, callee, fn);
    }
}
