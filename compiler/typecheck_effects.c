#define _POSIX_C_SOURCE 200809L

#include "typecheck_image.h"

/* What a call does besides returning a value: which error it can throw,
 * whether it suspends and where it runs. */

StrView tc_attribute_name(TcContext *ctx, const AstAttr *attr) {
    StrView name = attr->name;
    if (name.len && name.ptr[0] == '@') name = sv_make(name.ptr + 1, name.len - 1);
    for (size_t i = 0; i < name.len && name.ptr[i] != '<'; ++i) {
        size_t mark = name.ptr[i] == '.' ? 1u : name.ptr[i] == ':' && i + 1u < name.len && name.ptr[i + 1u] == ':' ? 2u : 0;
        if (!mark) continue;
        return tc_names_module(ctx, sv_make(name.ptr, i)) ? sv_make(name.ptr + i + mark, name.len - i - mark) : name;
    }
    return name;
}

static bool has_attribute(TcContext *ctx, const AstAttrList *attrs, const char *name) {
    for (uint32_t i = 0; i < attrs->count; ++i)
        if (sv_eq_cstr(tc_attribute_name(ctx, &attrs->items[i]), name)) return true;
    return false;
}

/* Thrown errors. */

TcType *tc_error_existential(TcContext *ctx) {
    StrView name = sv_from_cstr("Error");
    uint32_t tid = tc_find_typedef_idx(ctx, name);
    /* A type of the program, or one inside another type, can have this name too. */
    if (tid == TC_NO_INDEX || ctx->typedefs[tid].kind != TC_NOM_PROTOCOL)
        tid = tc_sdk_find_and_register_type(ctx, sv_from_cstr("Swift"), name);
    return tid == TC_NO_INDEX || ctx->typedefs[tid].kind != TC_NOM_PROTOCOL ? tc_mk_error(ctx)
                              : tc_with_exist(ctx, tc_mk_nominal(ctx, sv_from_cstr("Swift"), name, NULL, 0, tid),
                                              TC_EXIST_EXPLICIT);
}

static bool is_never(const TcType *type) {
    return type->kind == TC_TY_PRIM && type->as.prim == TC_PRIM_NEVER;
}

static bool is_error_existential(const TcContext *ctx, const TcType *type) {
    return type->kind == TC_TY_NOMINAL && type->as.nominal.type_def_idx < ctx->typedef_count &&
           ctx->typedefs[type->as.nominal.type_def_idx].kind == TC_NOM_PROTOCOL &&
           sv_eq_cstr(type->as.nominal.name, "Error");
}

bool tc_names_main_actor(StrView name) {
    /* Swift hands on what _Concurrency declares, and the interface of a header names it that way. */
    static const char *const names[] = {"MainActor", "_Concurrency.MainActor", "_Concurrency::MainActor", "Swift.MainActor", "Swift::MainActor"};
    for (size_t i = 0; i < sizeof(names) / sizeof(names[0]); ++i)
        if (sv_eq_cstr(name, names[i])) return true;
    return false;
}

/* A global actor declared in source, by the name of its attribute. */
TcType *tc_global_actor(TcContext *ctx, StrView name) {
    uint32_t tid = tc_find_typedef_idx(ctx, name);
    if (tid >= ctx->typedef_count) return NULL;
    const AstDecl *d = ctx->typedefs[tid].ast_decl;
    if (!d || d->kind == DECL_TYPEALIAS || !has_attribute(ctx, &d->attrs, "globalActor")) return NULL;
    return tc_build_owner_self_type(ctx, &ctx->typedefs[tid], tid);
}

/* The declarations of Dispatch are older than actors, so the language itself says what the main
 * queue is: where `main` is written out, these operations run their function on the main actor.
 * A queue that a variable holds can be any. */
void tc_give_main_queue(TcContext *ctx, const AstExpr *base, TcSpecCand *cands, uint32_t count) {
    static const char *const operations[] = {"sync", "async", "asyncAndWait", "asyncAfter", "concurrentPerform"};
    if (!ctx->opts.image || !base || base->kind != EXPR_MEMBER || !base->as.member.base ||
        !sv_eq_cstr(base->as.member.member.name, "main")) return;
    const AstExpr *type = base->as.member.base;
    if (!sv_eq_cstr(type->kind == EXPR_IDENT ? type->as.ident.name : type->kind == EXPR_MEMBER
                    ? type->as.member.member.name : sv_empty(), "DispatchQueue")) return;
    for (uint32_t i = 0; i < count; ++i) {
        TcSpecCand *c = &cands[i];
        if (c->image_id == SDK_NONE || c->owner_type_idx >= ctx->typedef_count ||
            !sv_eq_cstr(ctx->typedefs[c->owner_type_idx].module, "Dispatch")) continue;
        bool runs = false;
        for (size_t k = 0; k < sizeof(operations) / sizeof(*operations); ++k)
            runs |= c->debug_name && strcmp(c->debug_name, operations[k]) == 0;
        if (!runs || !c->param_count) continue;
        TcFuncParamInfo *params = ARENA_ALLOC_N(&ctx->arena, TcFuncParamInfo, c->param_count);
        memcpy(params, c->params, c->param_count * sizeof(*params));
        for (uint32_t p = 0; p < c->param_count; ++p) {
            const TcType *fn = tc_resolve(ctx, params[p].type);
            if (fn->kind != TC_TY_FUNC) continue;
            TcType *on_main = ARENA_ALLOC(&ctx->arena, TcType);
            *on_main = *fn;
            on_main->as.func.is_main_actor = true;
            params[p].type = on_main;
        }
        c->params = params;
    }
}

/* throws(Never) is the same as not throwing and throws(any Error) the same
 * as a plain throws. */
void tc_set_thrown(TcContext *ctx, TcType *fn, TcType *thrown) {
    thrown = tc_unwrap_alias(ctx, tc_resolve(ctx, thrown));
    if (is_never(thrown)) fn->as.func.is_throws = false;
    fn->as.func.thrown = is_never(thrown) || is_error_existential(ctx, thrown) ? NULL : thrown;
}

static void describe_isolation(TcContext *ctx, TcType *fn, const AstDecl *d) {
    if ((d->mods & MOD_NONSENDING) && fn->as.func.is_async) fn->as.func.is_caller_isolated = true;
    for (uint32_t i = 0; i < d->attrs.count; ++i) {
        const StrView name = tc_attribute_name(ctx, &d->attrs.items[i]);
        if (tc_names_main_actor(name)) fn->as.func.is_main_actor = true;
        else if (!fn->as.func.global_actor) fn->as.func.global_actor = tc_global_actor(ctx, name);
    }
}

/* A function used as a value: the parts of its type that the flags of the
 * declaration do not hold. */
void tc_describe_function(TcContext *ctx, TcType *fn, const AstDecl *d) {
    if (!d || (d->kind != DECL_FUNC && d->kind != DECL_INIT) || fn->kind != TC_TY_FUNC) return;
    if (d->as.func_decl.throws_type) {
        bool silent = ctx->silent, failed = ctx->spec_had_error;
        ctx->silent = true; /* the declaration itself reports a wrong type */
        tc_set_thrown(ctx, fn, tc_resolve_ast_type(ctx, d->as.func_decl.throws_type));
        ctx->silent = silent;
        ctx->spec_had_error = failed;
    }
    describe_isolation(ctx, fn, d);
}

/* The candidate for calling a function value has the effects of its type. */
void tc_call_function_value(TcSpecCand *cand, const TcType *fn) {
    cand->callee = fn;
    cand->is_throws = fn->as.func.is_throws;
    cand->is_async = fn->as.func.is_async;
    cand->thrown = fn->as.func.thrown;
}

/* The accessors of a property or subscript that are written out. */
static const AstAccessor *accessors(const AstDecl *d, StrView name, uint32_t *count) {
    const AstAccessor *list = NULL;
    *count = 0;
    if (d && d->kind == DECL_SUBSCRIPT) {
        list = d->as.func_decl.accessors;
        *count = d->as.func_decl.accessor_count;
    } else if (d && (d->kind == DECL_VAR || d->kind == DECL_LET)) {
        for (uint32_t b = 0; b < d->as.var_decl.binding_count; ++b) {
            const AstPatternBinding *pb = &d->as.var_decl.bindings[b];
            if (!pb->pattern || pb->pattern->kind != PAT_IDENT || !sv_eq(pb->pattern->as.ident.name, name)) continue;
            list = pb->accessors;
            *count = pb->accessor_count;
        }
    }
    return list;
}

/* The one that reads it. */
const AstAccessor *tc_getter(const AstDecl *d, StrView name) {
    uint32_t count;
    const AstAccessor *list = accessors(d, name, &count);
    for (uint32_t i = 0; i < count; ++i)
        if (sv_eq_cstr(list[i].kind, "get")) return &list[i];
    return NULL;
}

/* Whether it is changed by an accessor that leaves the value alone that it belongs to. */
bool tc_sets_elsewhere(const AstDecl *d, StrView name) {
    uint32_t count;
    const AstAccessor *list = accessors(d, name, &count);
    for (uint32_t i = 0; i < count; ++i)
        if (tc_accessor_writes(&list[i]) && (list[i].mods & MOD_NONMUTATING)) return true;
    return false;
}

/* Record an error leaving the current do body; NULL means its type could
 * not be determined. */
void tc_note_thrown(TcContext *ctx, TcType *type) {
    TcThrown *t = ctx->init_flow.thrown;
    if (!t || ctx->silent) return;
    ++t->count;
    type = type ? tc_unwrap_alias(ctx, tc_resolve(ctx, type)) : NULL;
    if (type && type->kind == TC_TY_GEN_PARAM && (!t->type || t->type == type)) {
        t->type = type;
        return;
    }
    if (!type || type->kind != TC_TY_NOMINAL || type->as.nominal.type_def_idx >= ctx->typedef_count)
        t->unknown = true;
    else if (ctx->typedefs[type->as.nominal.type_def_idx].kind == TC_NOM_PROTOCOL ||
             (t->type && (t->type->kind != TC_TY_NOMINAL ||
                          t->type->as.nominal.type_def_idx != type->as.nominal.type_def_idx)))
        t->existential = true;
    else
        t->type = type;
}

/* Reading a property can throw as well. */
void tc_note_getter(TcContext *ctx, const TcDeclRef *ref) {
    if (!ctx->init_flow.thrown || (ref->kind != TC_REF_PROPERTY && ref->kind != TC_REF_VAR)) return;
    const AstAccessor *get = tc_getter(ref->declaration, ref->name);
    if (get && get->is_throws)
        tc_note_thrown(ctx, get->throws_type ? tc_resolve_ast_type(ctx, get->throws_type)
                                             : tc_error_existential(ctx));
}

/* The function type of a parameter, which may be optional. */
static const TcType *function_type(TcContext *ctx, TcType *type) {
    type = type ? tc_unwrap_alias(ctx, tc_resolve(ctx, type)) : NULL;
    if (type && type->kind == TC_TY_OPTIONAL) type = tc_unwrap_alias(ctx, tc_resolve(ctx, type->as.inner));
    return type && type->kind == TC_TY_FUNC ? type : NULL;
}

/* A closure given to a call throws any Error if it throws at all, unless it says throws(E) itself.
 * That decides the error type of the call before the other arguments do. */
void tc_seed_thrown(TcContext *ctx, const TcSpecCand *cand, const TcSubst *sub, const AstCallArg *args,
                    uint32_t n, const AstTrailingClosure *trailing, const uint32_t *map, uint32_t count) {
    for (uint32_t i = 0; i < count; ++i) {
        const AstExpr *arg = i < n ? args[i].value : trailing[i - n].closure;
        if (!arg || arg->kind != EXPR_CLOSURE || arg->as.closure.throws_type) continue;
        const TcType *fn = function_type(ctx, cand->params[map[i]].type);
        if (!fn || !fn->as.func.thrown) continue;
        TcType *error = tc_resolve(ctx, tc_subst(ctx, fn->as.func.thrown, sub, 0));
        bool throws, async;
        if (error->kind != TC_TY_VAR) continue;
        tc_closure_effects(arg, &throws, &async);
        if (throws) (void)tc_unify(ctx, error, tc_error_existential(ctx), NULL);
    }
}

/* An error type that no argument decided is Never: the functions passed
 * for it do not throw. */
void tc_settle_thrown(TcContext *ctx, const TcSpecCand *cand, const TcSubst *sub, TcType *const *actual,
                      const uint32_t *map, uint32_t count) {
    for (uint32_t i = 0; i < count; ++i) {
        const TcType *fn = function_type(ctx, cand->params[map[i]].type);
        if (!fn || !fn->as.func.thrown) continue;
        TcType *error = tc_resolve(ctx, tc_subst(ctx, fn->as.func.thrown, sub, 0));
        if (error->kind != TC_TY_VAR || tc_resolve(ctx, actual[i])->kind == TC_TY_ERROR) continue;
        const TcType *passed = function_type(ctx, actual[i]);
        if (passed && passed->as.func.is_throws) continue;
        tc_trail_push(ctx, error->as.var.id);
        ctx->tvars[error->as.var.id].bound = tc_mk_never(ctx);
    }
}

/* An error type written in a declaration, as seen by one call of it. */
static TcType *declared_error(TcContext *ctx, const TcSpecCand *cand, const AstType *written, const TcSubst *sub) {
    /* It is written in the scope of the declaration. */
    TcTypeScope saved = {ctx->cur_self_type, ctx->cur_owner_idx, ctx->active_gen_count, ctx->in_extension};
    ctx->cur_self_type = NULL;
    ctx->cur_owner_idx = TC_NO_INDEX;
    if (cand->owner_type_idx < ctx->typedef_count && cand->is_member)
        tc_enter_type(ctx, cand->owner_type_idx, &(TcTypeScope){0});
    tc_push_gen_params(ctx, cand->owner_gen_params, cand->owner_gen_param_count);
    tc_push_gen_params(ctx, cand->gen_params, cand->gen_param_count);
    bool silent = ctx->silent, failed = ctx->spec_had_error;
    if (cand->self_type) ctx->cur_self_type = cand->self_type;
    /* The declaration itself reports a wrong type. */
    ctx->silent = true;
    TcType *type = tc_subst(ctx, tc_resolve_ast_type(ctx, written), sub, 0);
    ctx->silent = silent;
    ctx->spec_had_error = failed;
    tc_leave_type(ctx, &saved);
    return type;
}

/* The same for a candidate used as a value. */
void tc_describe_candidate(TcContext *ctx, TcType *fn, const TcSpecCand *cand, const TcSubst *sub) {
    const AstDecl *d = cand->declaration;
    if (cand->thrown) tc_set_thrown(ctx, fn, tc_subst(ctx, cand->thrown, sub, 0));
    else if (!d && cand->is_from_sdk && cand->is_throws) fn->as.func.thrown = tc_mk_error(ctx); /* maybe a typed one */
    if (!d || (d->kind != DECL_FUNC && d->kind != DECL_INIT)) return;
    if (d->as.func_decl.throws_type) tc_set_thrown(ctx, fn, declared_error(ctx, cand, d->as.func_decl.throws_type, sub));
    describe_isolation(ctx, fn, d);
}

typedef struct MayThrow {
    const TcContext *ctx;
    TcEffect effect;
} MayThrow;

static bool may_throw_enter(void *data, const AstExpr *e) {
    MayThrow *m = data;
    if (e->kind == EXPR_CLOSURE || (e->kind == EXPR_TRY && e->as.try_expr.qualifier.len)) return false;
    const TcExprMapSlot *slot = tc_expr_slot(m->ctx, e);
    if (slot && slot->effects && slot->effects->is_throws == TC_EFFECT_YES) m->effect = TC_EFFECT_YES;
    const TcDeclRef *read = e->kind == EXPR_IDENT || e->kind == EXPR_MEMBER ? tc_expr_decl(m->ctx, e) : NULL;
    if (read && (read->kind == TC_REF_PROPERTY || read->kind == TC_REF_VAR)) {
        const AstAccessor *get = tc_getter(read->declaration, read->name);
        if (get && get->is_throws) m->effect = TC_EFFECT_YES;
    }
    return true;
}

/* An argument for an autoclosure throws what is written in it. */
static TcEffect argument_throws(const TcContext *ctx, const AstExpr *arg) {
    MayThrow m = {ctx, TC_EFFECT_NO};
    TcWalker w = {.data = &m, .made = ctx, .enter_expr = may_throw_enter};
    tc_walk_expr(&w, arg);
    return m.effect;
}

/* `nil` and `.none` for an optional function: there is nothing that throws. */
static bool passes_nothing(const TcContext *ctx, const AstExpr *arg) {
    arg = tc_unwrap_parens(arg);
    if (arg->kind == EXPR_NIL) return true;
    const TcDeclRef *ref = arg->kind == EXPR_IMPLICIT_MEMBER || arg->kind == EXPR_MEMBER ? tc_expr_decl(ctx, arg) : NULL;
    return ref && ref->kind == TC_REF_CASE && !ref->declaration && sv_eq_cstr(ref->name, "none");
}

/* The two protocols of the language whose Failure says what a `rethrows` function throws. */
bool tc_is_asynchronous(const TcContext *ctx, uint32_t tid) {
    if (tid >= ctx->typedef_count || ctx->typedefs[tid].kind != TC_NOM_PROTOCOL) return false;
    const TcTypeDef *td = &ctx->typedefs[tid];
    return td->is_from_sdk && sv_eq_cstr(td->module, "_Concurrency") &&
           (sv_eq_cstr(td->name, "AsyncSequence") || sv_eq_cstr(td->name, "AsyncIteratorProtocol"));
}

/* What an asynchronous sequence or iterator throws; NULL and TC_EFFECT_UNKNOWN if that is not known. */
TcEffect tc_failure(TcContext *ctx, TcType *type, TcType **error) {
    /* This question must not count as a use in the program. */
    const uint32_t gaps = ctx->gap_count;
    const bool silent = ctx->silent;
    ctx->silent = true;
    *error = type ? tc_project_type(ctx, type, sv_from_cstr("Failure")) : NULL;
    ctx->silent = silent;
    ctx->gap_count = gaps;
    if (*error) *error = tc_unwrap_alias(ctx, tc_resolve(ctx, *error));
    if (*error && ((*error)->kind == TC_TY_ERROR || (*error)->kind == TC_TY_VAR)) *error = NULL;
    if (!*error) return TC_EFFECT_UNKNOWN;
    if (!is_never(*error)) return TC_EFFECT_YES;
    *error = NULL;
    return TC_EFFECT_NO;
}

static TcEffect either(TcEffect a, TcEffect b) {
    return a == TC_EFFECT_YES || b == TC_EFFECT_NO ? a : b;
}

/* Whether a sequence throws that the function is a member of, or that its signature demands. */
static TcEffect sequences_throw(TcContext *ctx, const TcSpecCand *cand) {
    TcType *error;
    TcEffect effect = TC_EFFECT_NO;
    /* The demands were checked where they are written, and without an SDK image not all of the library's are known. */
    const uint32_t gaps = ctx->gap_count;
    const bool silent = ctx->silent, failed = ctx->spec_had_error;
    ctx->silent = true;
    const uint32_t member_of = cand->default_protocol ? cand->default_protocol : cand->requirement_of;
    if (member_of && tc_is_asynchronous(ctx, member_of - 1u)) effect = tc_failure(ctx, cand->self_type, &error);
    uint32_t saved = tc_push_gen_params(ctx, cand->owner_gen_params, cand->owner_gen_param_count);
    tc_push_gen_params(ctx, cand->gen_params, cand->gen_param_count);
    for (uint32_t i = 0; i < cand->demand_count; ++i) {
        const AstType *parts[16];
        const uint32_t count = cand->demands[i].bound ? tc_bound_parts(ctx, cand->demands[i].bound, parts, 0, 16u) : 0;
        for (uint32_t k = 0; k < count; ++k) {
            const TcType *bound = tc_resolve_ast_type(ctx, parts[k]);
            if (bound->kind == TC_TY_NOMINAL && tc_is_asynchronous(ctx, bound->as.nominal.type_def_idx))
                effect = either(effect, tc_failure(ctx, cand->demands[i].lhs, &error));
        }
    }
    tc_pop_gen_params(ctx, saved);
    ctx->silent = silent;
    ctx->spec_had_error = failed;
    ctx->gap_count = gaps;
    return effect;
}

/* A parameter that is left out has its default value, which throws if its type does, whatever is written there. */
static bool default_throws(TcContext *ctx, const TcSpecCand *cand, const uint32_t *map, uint32_t count) {
    const AstDecl *d = cand->declaration;
    if (!d || (d->kind != DECL_FUNC && d->kind != DECL_INIT) || d->as.func_decl.param_count != cand->param_count) return false;
    for (uint32_t p = 0; p < cand->param_count; ++p) {
        const AstExpr *value = d->as.func_decl.params[p].default_val;
        const TcType *fn = value ? function_type(ctx, cand->params[p].type) : NULL;
        if (!fn || !fn->as.func.is_throws || passes_nothing(ctx, value)) continue;
        bool given = false;
        for (uint32_t i = 0; i < count; ++i) given |= map[i] == p;
        if (!given) return true;
    }
    return false;
}

/* A rethrowing function throws if a function passed to it does, or a sequence that it goes through. */
static TcEffect rethrows(TcContext *ctx, const TcSpecCand *cand, const AstExpr *const *args,
                         const uint32_t *map, uint32_t count, TcType **error, bool *by_default) {
    TcEffect effect = sequences_throw(ctx, cand);
    bool typed = false;
    for (uint32_t i = 0; i < count; ++i) {
        if (!function_type(ctx, cand->params[map[i]].type) || passes_nothing(ctx, args[i])) continue;
        TcType *passed = tc_expr_type(ctx, args[i]);
        /* An autoclosure is given a value, which can be a function itself. */
        const TcType *fn = cand->params[map[i]].facts.autoclosure ? NULL : function_type(ctx, passed);
        TcEffect one = fn ? (fn->as.func.is_throws ? TC_EFFECT_YES : TC_EFFECT_NO)
                     : !passed || passed->kind == TC_TY_ERROR ? TC_EFFECT_UNKNOWN : argument_throws(ctx, args[i]);
        if (fn && fn->as.func.thrown) typed = true;
        effect = either(effect, one);
    }
    *by_default = effect != TC_EFFECT_YES && default_throws(ctx, cand, map, count);
    if (*by_default) effect = TC_EFFECT_YES;
    /* What is rethrown is any Error. The library table can have the older form of what is now throws(E). */
    *error = effect == TC_EFFECT_YES && (cand->declaration || !typed) ? tc_error_existential(ctx) : NULL;
    return effect;
}

static bool runs_async(TcContext *ctx, const TcSpecCand *cand, const AstExpr *const *args, uint32_t count) {
    if (cand->is_async || !tc_awaits_argument(cand->declaration)) return cand->is_async;
    for (uint32_t i = 0; i < count; ++i) {
        if (!i || !args[i]) continue;
        const TcType *fn = function_type(ctx, tc_expr_type(ctx, args[i]));
        bool throws, async = fn && fn->as.func.is_async;
        /* A closure has the type that was asked for, whatever it does. */
        if (args[i]->kind == EXPR_CLOSURE) tc_closure_effects(args[i], &throws, &async);
        if (async) return true;
    }
    return false;
}

/* The library table leaves out that an extension fixes Failure to Never or
 * to any Error. Of two such overloads that run an asynchronous function,
 * the one that takes a throwing function is the one that can fail. */
void tc_bind_failure(TcContext *ctx, const TcSpecCand *cand, const TcSubst *sub) {
    if (!cand->is_init && !(cand->ref.is_static && cand->ref.kind == TC_REF_METHOD)) return;
    for (uint32_t i = 0; i < cand->owner_gen_param_count && i < cand->owner_type_arg_count; ++i) {
        TcType *failure = tc_resolve(ctx, cand->owner_type_args[i]);
        if (!sv_eq_cstr(cand->owner_gen_params[i].name, "Failure") || failure->kind != TC_TY_VAR) continue;
        for (uint32_t p = 0; p < cand->param_count; ++p) {
            const TcType *fn = function_type(ctx, tc_subst(ctx, cand->params[p].type, sub, 0));
            if (!fn || !fn->as.func.is_async) continue;
            TcType *error = !fn->as.func.is_throws ? tc_mk_prim(ctx, TC_PRIM_NEVER)
                          : fn->as.func.thrown ? fn->as.func.thrown : tc_error_existential(ctx);
            (void)tc_unify(ctx, failure, error, NULL);
            return;
        }
    }
}

/* The library table says that a member throws, but not a typed error. That
 * can only be one passed in by a function or the owner's own Failure. */
static TcType *library_error(TcContext *ctx, const TcSpecCand *cand, const TcSubst *sub) {
    for (uint32_t i = 0; i < cand->param_count; ++i) {
        const TcType *fn = function_type(ctx, cand->params[i].type);
        if (fn && fn->as.func.thrown) return tc_subst(ctx, fn->as.func.thrown, sub, 0);
    }
    for (uint32_t i = 0; i < cand->owner_gen_param_count; ++i)
        if (sv_eq_cstr(cand->owner_gen_params[i].name, "Failure")) return NULL;
    if (cand->is_member && cand->owner_type_idx < ctx->typedef_count &&
        ctx->typedefs[cand->owner_type_idx].kind == TC_NOM_PROTOCOL &&
        sv_starts_with_cstr(ctx->typedefs[cand->owner_type_idx].name, "Async")) return NULL;
    return tc_error_existential(ctx);
}

static bool names_error(TcContext *ctx, const AstType *t) {
    if (t && t->kind == TYPE_COMPOSITION) {
        for (uint32_t i = 0; i < t->as.comp.type_count; ++i)
            if (!names_error(ctx, t->as.comp.types[i])) return false;
        return true;
    }
    if (!t || t->kind != TYPE_NAMED) return false;
    const TcType *error = tc_error_existential(ctx);
    return error->kind == TC_TY_NOMINAL &&
           tc_nominal_is_subtype_of(ctx, error->as.nominal.type_def_idx, t->as.named.name.name, 0);
}

/* Whether the parameter `name` of a function has no other bound than Error and what each Error is. */
static bool any_error(TcContext *ctx, const AstDecl *d, StrView name) {
    const AstGenericClause *own = &d->as.func_decl.generics;
    const AstWhereClause *where = &d->as.func_decl.where_clause;
    for (uint32_t i = 0; i < own->param_count; ++i)
        if (sv_eq(own->params[i].name.name, name) && own->params[i].constraint && !names_error(ctx, own->params[i].constraint))
            return false;
    for (uint32_t i = 0; i < where->req_count; ++i) {
        const AstType *lhs = where->reqs[i].lhs, *rhs = where->reqs[i].rhs;
        bool about = lhs && lhs->kind == TYPE_NAMED && !lhs->as.named.base && sv_eq(lhs->as.named.name.name, name);
        if (about && (where->reqs[i].kind != REQ_CONFORM || !names_error(ctx, rhs))) return false;
    }
    return true;
}

/* `func f<E: Error>(_ g: () throws(E) -> Void) throws(E)` is what `rethrows` was before, and counts as that: E belongs to
 * the function itself and is asked for nothing but Error, and no parameter is a function that throws anything else. */
static bool passes_error_on(TcContext *ctx, const TcSpecCand *cand) {
    const AstDecl *d = cand->declaration;
    const AstType *written = d && (d->kind == DECL_FUNC || d->kind == DECL_INIT) ? d->as.func_decl.throws_type : NULL;
    if (d && (!written || written->kind != TYPE_NAMED || written->as.named.base)) return false;
    if (d && !any_error(ctx, d, written->as.named.name.name)) return false;
    const TcType *own = d ? NULL : cand->thrown;
    if (!d && (!own || own->kind != TC_TY_GEN_PARAM)) return false;
    uint32_t id = TC_NO_INDEX;
    for (uint32_t g = 0; g < cand->gen_param_count; ++g)
        if (own ? cand->gen_params[g].id == own->as.gen_param.id
                : sv_eq(cand->gen_params[g].name, written->as.named.name.name)) id = cand->gen_params[g].id;
    if (id == TC_NO_INDEX) return false;
    for (uint32_t i = 0; i < cand->param_count; ++i) {
        const TcType *fn = tc_unwrap_alias(ctx, tc_resolve(ctx, cand->params[i].type));
        if (fn->kind != TC_TY_FUNC || !fn->as.func.is_throws) continue;
        const TcType *thrown = fn->as.func.thrown ? tc_resolve(ctx, fn->as.func.thrown) : NULL;
        if (!thrown || thrown->kind != TC_TY_GEN_PARAM || thrown->as.gen_param.id != id) return false;
    }
    return true;
}

/* The arguments that are functions which throw. */
static uint32_t throwing_arguments(TcContext *ctx, const TcSpecCand *cand, const AstExpr *const *args, const uint32_t *map,
                                   uint32_t count, const AstExpr *const **out) {
    const AstExpr **found = NULL;
    uint32_t n = 0;
    for (uint32_t i = 0; i < count; ++i) {
        const TcFuncParamInfo *p = &cand->params[map[i]];
        const TcType *fn = !p->facts.autoclosure && function_type(ctx, p->type) ? function_type(ctx, tc_expr_type(ctx, args[i])) : NULL;
        if (!fn || !fn->as.func.is_throws || passes_nothing(ctx, args[i])) continue;
        if (!found) found = ARENA_ALLOC_N(&ctx->arena, const AstExpr *, count);
        found[n++] = args[i];
    }
    *out = found;
    return n;
}

/* Keep the effects of a committed call and add its error to the do body. */
void tc_record_effects(TcContext *ctx, const TcSpecCand *cand, const TcSubst *sub,
                       const AstExpr *const *args, const uint32_t *map, uint32_t count) {
    const AstDecl *d = cand->declaration;
    TcEffect throws = cand->is_throws ? TC_EFFECT_YES : TC_EFFECT_NO;
    TcType *error = NULL;
    bool by_default = false;
    bool builtin = !d && !cand->is_from_sdk && !cand->callee && !cand->is_init && !cand->is_enum_case;
    if (cand->is_rethrows || (builtin && !cand->is_throws)) {
        throws = rethrows(ctx, cand, args, map, count, &error, &by_default);
    } else if (cand->is_throws) {
        const AstAccessor *get = tc_getter(d, sv_empty());
        const AstType *written = get ? get->throws_type
            : d && (d->kind == DECL_FUNC || d->kind == DECL_INIT) ? d->as.func_decl.throws_type : NULL;
        if (cand->thrown) error = tc_subst(ctx, cand->thrown, sub, 0);
        else if (written) error = declared_error(ctx, cand, written, sub);
        else if (d || cand->callee) error = tc_error_existential(ctx);
        else error = library_error(ctx, cand, sub);
        if (error) error = tc_unwrap_alias(ctx, tc_resolve(ctx, error));
        if (error && is_never(error)) {
            throws = TC_EFFECT_NO;
            error = NULL;
        }
    }
    if (throws != TC_EFFECT_NO) tc_note_thrown(ctx, error);
    bool async = runs_async(ctx, cand, args, count);
    if (!ctx->current_expr || (throws == TC_EFFECT_NO && !async)) return;
    TcCallEffects *effects = ARENA_ALLOC(&ctx->arena, TcCallEffects);
    effects->is_throws = throws;
    effects->error_type = error;
    effects->is_async = async ? TC_EFFECT_YES : TC_EFFECT_NO;
    effects->by_default = by_default;
    effects->only_passes_on = cand->is_rethrows || (builtin && !cand->is_throws) || passes_error_on(ctx, cand);
    if (effects->only_passes_on) effects->given_count = throwing_arguments(ctx, cand, args, map, count, &effects->given);
    tc_ensure_expr_slot(ctx, ctx->current_expr)->effects = effects;
}

/* Whether a `try` covers a resolved call that turned out not to throw. */
bool tc_throws_nothing(const TcContext *ctx, const AstExpr *e) {
    while (e && (e->kind == EXPR_AWAIT || e->kind == EXPR_UNSAFE)) e = e->as.unary.inner;
    const TcExprMapSlot *slot = e ? tc_expr_slot(ctx, e) : NULL;
    return slot && slot->call && (!slot->effects || slot->effects->is_throws == TC_EFFECT_NO);
}

/* The type of error in a catch clause. */
TcType *tc_caught_error_type(TcContext *ctx, const AstStmt *s, const TcThrown *t) {
    if (s->as.do_stmt.throws_type) return tc_resolve_ast_type(ctx, s->as.do_stmt.throws_type);
    /* The errors of a do statement in a closure are not looked at. */
    if (t->existential || !t->count || ctx->in_closure) return tc_error_existential(ctx);
    return t->unknown ? tc_mk_unknown(ctx) : t->type;
}

/* Every error converts to the class that the library bridges errors to. */
static bool names_bridged_error(const AstType *t) {
    return t && t->kind == TYPE_NAMED && sv_eq_cstr(t->as.named.name.name, "NSError");
}

/* A pattern that matches every error, judged by its form alone. */
static bool matches_everything(const AstPattern *p) {
    while (p && (p->kind == PAT_VALUE_BINDING || (p->kind == PAT_TUPLE && p->as.tuple.elem_count == 1)))
        p = p->kind == PAT_TUPLE ? p->as.tuple.elems[0].pat : p->as.binding.inner;
    if (!p) return true;
    if (p->kind == PAT_EXPR) {
        const AstExpr *e = p->as.expr_pat.expr;
        if (e && e->kind == EXPR_CAST && names_bridged_error(e->as.cast.type)) e = e->as.cast.expr;
        return e && (e->kind == EXPR_IDENT || e->kind == EXPR_WILDCARD);
    }
    if (p->kind == PAT_IS) return names_bridged_error(p->as.is_pat.type) && matches_everything(p->as.is_pat.sub);
    return p->kind == PAT_WILDCARD || p->kind == PAT_IDENT;
}

bool tc_catches_everything(const AstStmt *s) {
    for (uint32_t i = 0; i < s->as.do_stmt.catch_count; ++i) {
        const AstCatchClause *c = &s->as.do_stmt.catches[i];
        if (!c->pattern_count) return true;
        for (uint32_t p = 0; p < c->pattern_count; ++p)
            if (matches_everything(c->patterns[p]) && !(c->where_clauses && c->where_clauses[p])) return true;
    }
    return false;
}

/* The effects of a closure without a signature follow from the `try`,
 * `throw` and `await` in its own body, before any type is known. */
typedef struct ClosureEffects {
    const TcWalker *walker;
    bool throws, async;
    unsigned handled;              /* enclosing try?, try! and exhaustive do */
} ClosureEffects;

static bool closure_enter_expr(void *data, const AstExpr *e) {
    ClosureEffects *fx = data;
    if (e->kind == EXPR_CLOSURE) return false;
    if (e->kind == EXPR_AWAIT) fx->async = true;
    if (e->kind == EXPR_TRY) {
        if (e->as.try_expr.qualifier.len) ++fx->handled;
        else if (!fx->handled) fx->throws = true;
    }
    return true;
}

static void closure_leave_expr(void *data, const AstExpr *e) {
    ClosureEffects *fx = data;
    if (e->kind == EXPR_TRY && e->as.try_expr.qualifier.len) --fx->handled;
}

static bool closure_enter_stmt(void *data, const AstStmt *s) {
    ClosureEffects *fx = data;
    if (s->kind == STMT_THROW && !fx->handled) fx->throws = true;
    if (s->kind == STMT_FOR_IN) {
        if (s->as.for_in.is_await) fx->async = true;
        if (s->as.for_in.is_try && !fx->handled) fx->throws = true;
    }
    if (s->kind != STMT_DO || !tc_catches_everything(s)) return true;
    ++fx->handled;
    for (uint32_t i = 0; i < s->as.do_stmt.body_count; ++i) tc_walk_stmt(fx->walker, s->as.do_stmt.body[i]);
    --fx->handled;
    for (uint32_t i = 0; i < s->as.do_stmt.catch_count; ++i)
        for (uint32_t k = 0; k < s->as.do_stmt.catches[i].body_count; ++k)
            tc_walk_stmt(fx->walker, s->as.do_stmt.catches[i].body[k]);
    return false;
}

/* Of what is declared in a closure only the initial values of variables run as a part of it. */
static bool closure_enter_decl(void *data, const AstDecl *d) {
    ClosureEffects *fx = data;
    if ((d->kind == DECL_LET || d->kind == DECL_VAR) && (d->mods & MOD_ASYNC)) {
        fx->async = true;
        return false; /* the initializer is a child task of its own */
    }
    return d->kind == DECL_LET || d->kind == DECL_VAR || d->kind == DECL_IF_CONFIG || d->kind == DECL_STMT;
}

void tc_closure_effects(const AstExpr *closure, bool *throws, bool *async) {
    ClosureEffects fx = {0};
    TcWalker w = {.data = &fx, .enter_expr = closure_enter_expr, .leave_expr = closure_leave_expr,
                  .enter_stmt = closure_enter_stmt, .enter_decl = closure_enter_decl,
                  .no_accessors = true};
    fx.walker = &w;
    for (uint32_t i = 0; i < closure->as.closure.body_count; ++i) tc_walk_stmt(&w, closure->as.closure.body[i]);
    *throws = closure->as.closure.is_throws || fx.throws;
    *async = closure->as.closure.is_async || fx.async;
}

bool tc_closure_waits(const AstExpr *closure) {
    bool throws, async;
    tc_closure_effects(closure, &throws, &async);
    return async;
}

/* A recorded answer, or that of a known declaration without effects. */
TcCallEffects tc_call_effects(const TcContext *ctx, const AstExpr *expr) {
    TcCallEffects unknown = {.is_async = TC_EFFECT_UNKNOWN, .is_throws = TC_EFFECT_UNKNOWN,
                             .leaves_actor = TC_EFFECT_UNKNOWN};
    const TcExprMapSlot *slot = ctx && expr ? tc_expr_slot(ctx, expr) : NULL;
    if (slot && slot->effects) return *slot->effects;
    if (!slot || !slot->decl || (slot->decl->library && !slot->call)) return unknown;
    return (TcCallEffects){.isolation = {.kind = TC_ISOLATION_NONE}};
}

static bool same_nominal(const TcType *a, const TcType *b) {
    return a->kind == TC_TY_NOMINAL && b->kind == TC_TY_NOMINAL &&
           a->as.nominal.type_def_idx == b->as.nominal.type_def_idx;
}

/* Only two different error types without subtypes are surely incompatible. */
bool tc_error_cannot_be(const TcContext *ctx, const TcType *from, const TcType *to) {
    if (from && to && from->kind == TC_TY_NOMINAL && (is_never(to) || to->kind == TC_TY_GEN_PARAM)) return true;
    if (!from || !to || to->kind != TC_TY_NOMINAL || same_nominal(from, to) ||
        to->as.nominal.type_def_idx >= ctx->typedef_count) return false;
    const TcTypeDef *target = &ctx->typedefs[to->as.nominal.type_def_idx];
    if (from->kind != TC_TY_NOMINAL || from->as.nominal.type_def_idx >= ctx->typedef_count) return false;
    const TcTypeDef *source = &ctx->typedefs[from->as.nominal.type_def_idx];
    if (target->kind == TC_NOM_PROTOCOL || target->kind == TC_NOM_CLASS || target->kind == TC_NOM_TYPEALIAS) return false;
    return source->kind == TC_NOM_STRUCT || source->kind == TC_NOM_ENUM || source->kind == TC_NOM_CLASS ||
           (source->kind == TC_NOM_PROTOCOL && sv_eq_cstr(source->name, "Error"));
}
