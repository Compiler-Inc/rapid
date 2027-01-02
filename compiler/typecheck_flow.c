#define _POSIX_C_SOURCE 200809L

#include "typecheck_image.h"

/* The walk after checking, when every expression has its type and its
 * declaration. It records what each call does (tc_call_effects) and reports
 * the rules that depend on where an expression stands: which function,
 * closure, do statement or loop is around it, and what is marked with `try`
 * and `await`. Whatever is not known stays without a report. */

/* An error that leaves an expression. */
typedef struct Site {
    SrcLoc loc;
    TcType *error;                 /* NULL if not known */
    bool is_throw;                 /* a throw statement */
    bool declared;                 /* what throws is declared in the sources */
    bool certain;                  /* it can throw even if no argument of the function does */
    struct Site *next;
} Site;

/* The innermost do statement with catch clauses, or a try? or try!. */
typedef struct Handler {
    struct Handler *outer;
    bool keeps_all;
    TcType *error;                 /* E of do throws(E) */
    Site *sites, **tail;
} Handler;

typedef struct Label {
    struct Label *outer;
    StrView name;
    bool is_loop;
} Label;

typedef enum BodyKind { BODY_TOP, BODY_FUNC, BODY_CLOSURE, BODY_VALUE, BODY_DEFER } BodyKind;

typedef struct Body {
    struct Body *outer;
    const void *owner;             /* TcSymbol.home of the locals declared here */
    BodyKind kind;
    TcEffect async, throws;        /* what is allowed to leave it */
    TcType *error;                 /* E of throws(E) */
    TcIsolation isolation;
    bool self_inout;               /* self is a value that can */
    bool self_free;                /* an init or deinit, which has self for itself */
    bool self_rebound;             /* a capture list declares its own self */
    bool self_type;                /* self is a type, in a static member */
    bool escapes, sendable;        /* of a closure */
    bool runs_async;               /* certainly an asynchronous context */
    bool rethrows;
    bool rethrows_conformance;     /* allowed to call throwing code via a @rethrows protocol conformance */
    bool passes_on;                /* a catch clause that only sees errors of the arguments */
    bool older;                    /* a closure for a function from before concurrency, which nobody could tell its actor */
    const TcSymbol *taken;         /* the captured variable reported last */
    Handler *handler;
    Label *labels;
    uint32_t loops, switches, tries, awaits;
} Body;

/* The types around the current declaration. */
typedef struct Lexical {
    struct Lexical *outer;
    const AstDecl *decl;
    uint32_t type, file;
} Lexical;

/* Values that `consume` or a consuming parameter ended, newest first. */
typedef struct Ended {
    struct Ended *next;
    const TcSymbol *symbol;
    bool alive;                    /* given a new value */
} Ended;

typedef struct Flow {
    TcContext *ctx;
    TcIsolationMap *map;
    TcWalker walker;
    Body *body;
    Lexical *types;
    Ended *ended;
    const AstExpr *given;          /* the closure in parentheses or beside an operator that is an argument */
    uint32_t file;
} Flow;

static void walk_body(Flow *f, AstStmt *const *stmts, uint32_t count) {
    for (uint32_t i = 0; i < count; ++i) tc_walk_stmt(&f->walker, stmts[i]);
}

/* The body of `owner`, or what its result builder makes of it. */
static void walk_whole_body(Flow *f, AstStmt *const *body, uint32_t count, const void *owner) {
    (void)tc_built_body(f->ctx, tc_body_key(body, count, owner), &body, &count, NULL);
    walk_body(f, body, count);
}

static const AstExpr *plain(const AstExpr *e) {
    while (e && ((e->kind == EXPR_TUPLE && e->as.tuple.elem_count == 1 && !e->as.tuple.elems[0].label.len &&
                  e->as.tuple.elems[0].value->kind != EXPR_REPEAT) ||
                 e->kind == EXPR_UNSAFE))
        e = e->kind == EXPR_TUPLE ? e->as.tuple.elems[0].value : e->as.unary.inner;
    return e;
}

static const TcSymbol *variable(const Flow *f, const AstExpr *e) {
    const TcDeclRef *ref = e && e->kind == EXPR_IDENT ? tc_expr_decl(f->ctx, e) : NULL;
    return ref && ref->kind == TC_REF_VAR ? ref->binding : NULL;
}

static TcType *known_type(const Flow *f, const AstExpr *e) {
    TcType *t = e ? tc_expr_type(f->ctx, e) : NULL;
    return t ? tc_unwrap_alias(f->ctx, tc_resolve(f->ctx, t)) : NULL;
}

static bool has_attribute(const AstAttrList *attrs, const char *name) {
    for (uint32_t i = 0; i < attrs->count; ++i)
        if (sv_eq_cstr(attrs->items[i].name, name)) return true;
    return false;
}

/* Errors. */

static void leaves_body(Flow *f, const Site *s, bool through_catch) {
    const Body *b = f->body;
    if (b->throws == TC_EFFECT_NO) {
        tc_diag_emit(f->ctx, TC_DIAG_ERROR, s->loc,
                     through_catch ? "errors thrown from here are not handled because the enclosing catch is not exhaustive"
                     : s->is_throw ? "error is not handled because the enclosing function is not declared 'throws'"
                                   : "errors thrown from here are not handled");
    } else if (b->throws == TC_EFFECT_YES && (s->declared || s->is_throw) && tc_error_cannot_be(f->ctx, s->error, b->error)) {
        tc_diag_emit(f->ctx, TC_DIAG_ERROR, s->loc, "thrown expression type '%s' cannot be converted to error type '%s'",
                     tc_ty_str(f->ctx, s->error), tc_ty_str(f->ctx, b->error));
    } else if (b->rethrows && s->certain) {
        tc_diag_emit(f->ctx, TC_DIAG_ERROR, s->loc, "a function declared 'rethrows' may only throw if its parameter does");
    }
}

static void raise(Flow *f, Site site, bool through_catch) {
    Handler *h = f->body->handler;
    if (!h) {
        leaves_body(f, &site, through_catch);
    } else if (h->error && (site.declared || site.is_throw) && tc_error_cannot_be(f->ctx, site.error, h->error)) {
        tc_diag_emit(f->ctx, TC_DIAG_ERROR, site.loc, "thrown expression type '%s' cannot be converted to error type '%s'",
                     tc_ty_str(f->ctx, site.error), tc_ty_str(f->ctx, h->error));
    } else if (!h->keeps_all) {
        Site *kept = ARENA_ALLOC(&f->ctx->arena, Site);
        *kept = site;
        kept->next = NULL;
        *h->tail = kept;
        h->tail = &kept->next;
    }
}

/* The one type of all errors that leave a do statement, or NULL if it is not known. */
static TcType *leaving_type(Flow *f, const Handler *h) {
    if (h->error) return h->error;
    TcType *any = tc_error_existential(f->ctx), *type = NULL;
    if (f->body->kind == BODY_CLOSURE) return any;
    for (const Site *site = h->sites; site; site = site->next) {
        /* A throw statement gives any Error, whatever it throws. */
        if (site->is_throw) return any;
        if (!site->error) return NULL;
        if (type && !tc_type_same(f->ctx, type, site->error)) return any;
        type = site->error;
    }
    return type;
}

static TcType *declared_type(Flow *f, const AstType *written);

static void check_do(Flow *f, const AstStmt *s) {
    Body *b = f->body;
    Handler h = {.outer = b->handler, .error = declared_type(f, s->as.do_stmt.throws_type)};
    h.tail = &h.sites;
    if (s->as.do_stmt.catch_count) b->handler = &h;
    walk_body(f, s->as.do_stmt.body, s->as.do_stmt.body_count);
    b->handler = h.outer;
    /* Only a clause without a condition ends an error, even if the clauses
     * name every case of its type. */
    if (!tc_catches_everything(s))
        for (Site *site = h.sites; site; site = site->next) {
            Site left = *site;
            TcType *type = leaving_type(f, &h);
            if (type) left.error = type;
            raise(f, left, true);
        }
    bool passes_on = b->passes_on, certain = false;
    for (const Site *site = h.sites; site; site = site->next) certain |= site->certain;
    b->passes_on = !certain;
    for (uint32_t i = 0; i < s->as.do_stmt.catch_count; ++i) {
        const AstCatchClause *c = &s->as.do_stmt.catches[i];
        for (uint32_t k = 0; k < c->pattern_count; ++k) {
            tc_walk_pattern(&f->walker, c->patterns[k]);
            if (c->where_clauses) tc_walk_expr(&f->walker, c->where_clauses[k]);
        }
        walk_body(f, c->body, c->body_count);
    }
    b->passes_on = passes_on;
}

/* Isolation. */

static bool is_self(const AstExpr *e) {
    e = plain(e);
    return e && (e->kind == EXPR_SELF || e->kind == EXPR_SUPER ||
                 (e->kind == EXPR_IDENT && sv_eq_cstr(e->as.ident.name, "self")));
}

static bool is_isolated(const AstParam *p) {
    for (const AstType *t = p ? p->type : NULL; t && t->kind == TYPE_ATTRIBUTED; t = t->as.attributed.inner)
        if (ast_has_specifier(t, "isolated")) return true;
    return false;
}

/* Whether a use of something isolated leaves the isolation of the body.
 * `receiver` is NULL if the member is used without one. */
static TcEffect leaves(Flow *f, const TcIsolation *to, const AstExpr *receiver, bool member) {
    const Body *b = f->body;
    if (to->kind == TC_ISOLATION_NONE || to->kind == TC_ISOLATION_CALLER) return TC_EFFECT_NO;
    if (to->kind == TC_ISOLATION_UNKNOWN || to->kind == TC_ISOLATION_DYNAMIC) return TC_EFFECT_UNKNOWN;
    bool own = member && (!receiver || is_self(receiver));
    if (own) {
        for (const Body *around = b; around; around = around->outer) {
            /* In a static member the name can only mean another, static one. */
            if (around->self_rebound || around->self_free || around->self_type) return TC_EFFECT_UNKNOWN;
            if (around->kind == BODY_FUNC) break;
        }
    }
    if (b->isolation.kind == TC_ISOLATION_UNKNOWN || b->isolation.kind == TC_ISOLATION_CALLER ||
        b->isolation.kind == TC_ISOLATION_DYNAMIC) return TC_EFFECT_UNKNOWN;
    if (to->kind == TC_ISOLATION_GLOBAL_ACTOR) return tc_same_actor(to, &b->isolation) ? TC_EFFECT_NO : TC_EFFECT_YES;
    if (own) return b->isolation.kind == TC_ISOLATION_ACTOR ? TC_EFFECT_NO : TC_EFFECT_YES;
    const TcSymbol *v = variable(f, plain(receiver));
    if (!v) return b->isolation.kind == TC_ISOLATION_ACTOR ? TC_EFFECT_UNKNOWN : TC_EFFECT_YES;
    return is_isolated(v->param) ? TC_EFFECT_NO : TC_EFFECT_YES;
}

/* Effects. */

static const char *noun(const TcDeclRef *ref) {
    switch (ref ? ref->kind : TC_REF_NONE) {
        case TC_REF_VAR: case TC_REF_PROPERTY: return "property access";
        case TC_REF_SUBSCRIPT: return "subscript access";
        case TC_REF_OPERATOR: return "operator";
        default: return "call";
    }
}

/* Before language mode 6 a data race that the compiler finds is mostly a warning. */
static bool races_are_errors(const Flow *f) {
    return !f->ctx->opts.language_mode || f->ctx->opts.language_mode >= 6u;
}

/* Whether captures, conversions, shared variables and promises of Sendable are for this pass to judge. */
static bool judges_races(const Flow *f) {
    return races_are_errors(f) && !f->ctx->opts.races_elsewhere;
}

/* Then only an actor that the source names keeps others out, and not from its constants. Who is on
 * an actor without having asked for it is only warned too. */
static bool keeps_out(const Flow *f, const AstExpr *e, const TcDeclRef *ref, const TcIsolation *isolation) {
    bool older = isolation->is_preconcurrency || f->body->isolation.is_preconcurrency;
    for (const Body *b = f->body; !older && b && (b->kind == BODY_CLOSURE || b->kind == BODY_DEFER); b = b->outer)
        older = b->older || b->isolation.is_preconcurrency;
    if (older && (!f->body->runs_async || !races_are_errors(f))) return false;
    if (e->kind != EXPR_CALL && ref && ref->declaration && ref->declaration->kind == DECL_LET &&
        isolation->is_default && !isolation->is_preconcurrency &&
        tc_sendable(f->ctx, f->map, tc_expr_type(f->ctx, e), false) == TC_EFFECT_YES)
        return false;
    if (races_are_errors(f)) return true;
    for (const Body *b = f->body; b; b = b->outer)
        if (b->isolation.is_default) return false;
    return !isolation->is_default &&
           !(e->kind != EXPR_CALL && ref && ref->declaration && ref->declaration->kind == DECL_LET);
}

/* `value` is set for the call of a function value, whose type says it all. */
static void check_effects(Flow *f, const AstExpr *e, const TcDeclRef *ref, const TcCallEffects *fx, bool value,
                          bool certain) {
    Body *b = f->body;
    bool declared = ref && (ref->declaration || value);
    if (fx->is_throws == TC_EFFECT_YES) {
        if (b->tries) raise(f, (Site){.loc = e->loc, .error = fx->error_type,
                                 .declared = declared || (ref && ref->binding),
                                 .certain = certain}, false);
        else if (declared || (ref && ref->binding))
            tc_diag_emit(f->ctx, TC_DIAG_ERROR, e->loc, "%s can throw but is not marked with 'try'", noun(ref));
    }
    bool crosses = (declared || (ref && ref->binding)) && fx->leaves_actor == TC_EFFECT_YES &&
                   keeps_out(f, e, ref, &fx->isolation);
    if (fx->is_async != TC_EFFECT_YES && !crosses) return;
    if (b->async == TC_EFFECT_NO) {
        if (fx->is_async == TC_EFFECT_YES)
            tc_diag_emit(f->ctx, TC_DIAG_ERROR, e->loc, "'async' %s in a function that does not support concurrency", noun(ref));
        else
            tc_diag_emit(f->ctx, TC_DIAG_ERROR, e->loc,
                         "%s isolated to an actor cannot be used from outside of it in a synchronous context: '%.*s'",
                         noun(ref), (int)ref->name.len, ref->name.ptr);
    } else if (!b->awaits && (declared || (ref && ref->binding))) {
        tc_diag_emit(f->ctx, TC_DIAG_ERROR, e->loc, "expression is 'async' but is not marked with 'await'");
    }
}

static void keep_effects(Flow *f, const AstExpr *e, TcCallEffects fx) {
    if (fx.is_async == TC_EFFECT_NO && fx.is_throws == TC_EFFECT_NO && fx.isolation.kind == TC_ISOLATION_NONE &&
        fx.leaves_actor == TC_EFFECT_NO) return;
    TcCallEffects *kept = ARENA_ALLOC(&f->ctx->arena, TcCallEffects);
    *kept = fx;
    tc_ensure_expr_slot(f->ctx, e)->effects = kept;
}

static TcIsolation isolation_of(Flow *f, const TcDeclRef *ref) {
    if (ref->declaration) return tc_declared_isolation(f->ctx, f->map, ref->declaration);
    if (ref->library) return tc_library_isolation(f->ctx, ref);
    bool plain_kind = ref->kind == TC_REF_VAR || ref->kind == TC_REF_CASE || ref->origin == TC_ORIGIN_BUILTIN;
    return (TcIsolation){.kind = plain_kind ? TC_ISOLATION_NONE : TC_ISOLATION_UNKNOWN};
}

/* The function that is called through a variable, maybe with `f?(...)`. */
static const TcType *function_value(const Flow *f, const AstExpr *callee) {
    const TcType *t = known_type(f, callee);
    if (t && t->kind == TC_TY_OPTIONAL) t = tc_unwrap_alias(f->ctx, tc_resolve(f->ctx, t->as.inner));
    return t;
}

/* A function value runs where its type says. */
static TcIsolation isolation_of_value(Flow *f, const TcType *fn) {
    if (!fn || fn->kind != TC_TY_FUNC) return (TcIsolation){.kind = TC_ISOLATION_UNKNOWN};
    if (fn->as.func.is_main_actor) return (TcIsolation){.kind = TC_ISOLATION_GLOBAL_ACTOR, .actor = tc_main_actor(f->ctx)};
    if (fn->as.func.global_actor) return (TcIsolation){.kind = TC_ISOLATION_GLOBAL_ACTOR, .actor = fn->as.func.global_actor};
    if (fn->as.func.is_caller_isolated) return (TcIsolation){.kind = TC_ISOLATION_CALLER};
    return (TcIsolation){.kind = fn->as.func.is_isolated_any ? TC_ISOLATION_DYNAMIC : TC_ISOLATION_NONE};
}

typedef struct FindThrow {
    const TcContext *ctx;
    bool found;
} FindThrow;

static bool find_throw(void *data, const AstExpr *e) {
    FindThrow *t = data;
    if (e->kind == EXPR_CLOSURE || (e->kind == EXPR_TRY && e->as.try_expr.qualifier.len)) return false;
    const TcExprMapSlot *slot = tc_expr_slot(t->ctx, e);
    if (slot && slot->effects && slot->effects->is_throws == TC_EFFECT_YES) t->found = true;
    return true;
}

/* Reading a variable of `async let` waits for its value and its error. */
static bool async_let(const Flow *f, const TcDeclRef *ref, TcCallEffects *fx) {
    const AstDecl *d = ref->kind == TC_REF_VAR ? ref->declaration : NULL;
    if (!d || d->kind != DECL_LET || !(d->mods & MOD_ASYNC)) return false;
    FindThrow t = {f->ctx, false};
    TcWalker w = {.data = &t, .made = f->ctx, .enter_expr = find_throw};
    for (uint32_t b = 0; b < d->as.var_decl.binding_count; ++b)
        if (d->as.var_decl.binding_count == 1) tc_walk_expr(&w, d->as.var_decl.bindings[b].init);
    fx->is_async = TC_EFFECT_YES;
    fx->is_throws = t.found ? TC_EFFECT_YES : TC_EFFECT_NO;
    return true;
}

/* Inside its module a constant or a stored variable of a struct can be read from every actor if its
 * type is Sendable. Not so what is made at its first use, on the actor. */
static TcEffect storage_leaves(Flow *f, const TcDeclRef *ref, TcType *type) {
    const AstDecl *d = ref->declaration;
    uint32_t owner, file;
    if (!d || !tc_is_stored(d) || (d->mods & MOD_LAZY)) return TC_EFFECT_YES;
    if (!tc_declared_in(f->map, d, &owner, &file)) return TC_EFFECT_UNKNOWN;
    if ((d->mods & (MOD_STATIC | MOD_CLASS)) || (owner == TC_NO_INDEX && !tc_may_be_script(f->map))) return TC_EFFECT_YES;
    if (d->kind == DECL_VAR && (owner == TC_NO_INDEX || f->ctx->typedefs[owner].kind != TC_NOM_STRUCT)) return TC_EFFECT_YES;
    for (uint32_t i = 0; owner != TC_NO_INDEX && d->attrs.count && i < f->ctx->typedefs[owner].member_count; ++i)
        if (f->ctx->typedefs[owner].members[i].ast_decl == d && f->ctx->typedefs[owner].members[i].wrapping)
            return TC_EFFECT_YES; /* the wrapper is stored, this is computed */
    TcEffect sendable = tc_sendable(f->ctx, f->map, type, false);
    if (sendable == TC_EFFECT_YES && !tc_is_imported(file) && (d->kind == DECL_LET || !d->attrs.count)) return TC_EFFECT_NO;
    return sendable == TC_EFFECT_NO ? TC_EFFECT_YES : TC_EFFECT_UNKNOWN;
}

/* In a rethrows function: whether something declared to throw can do it although no parameter does. A function
 * declared in its body is left alone, as it can call the parameters, and so is one that a conformance to a @rethrows
 * protocol gives. The library has two such protocols, the ones that `for try await` is made of. */
static bool declared_to_throw(const Flow *f, const TcDeclRef *ref) {
    const TcSymbol *local = ref->kind == TC_REF_FUNC && ref->origin == TC_ORIGIN_SOURCE ? ref->binding : NULL;
    if (local && local->home == f->body->owner) return false;
    uint32_t owner = ref->owner_type - 1u;
    const TcTypeDef *td = owner < f->ctx->typedef_count ? &f->ctx->typedefs[owner] : NULL;
    if (!td || td->kind != TC_NOM_PROTOCOL || ref->kind == TC_REF_PROPERTY || ref->kind == TC_REF_SUBSCRIPT) return true;
    if (sv_eq_cstr(td->module, "_Concurrency") &&
        (sv_eq_cstr(td->name, "AsyncIteratorProtocol") || sv_eq_cstr(td->name, "AsyncSequence"))) return false;
    return !td->ast_decl || !has_attribute(&td->ast_decl->attrs, "@rethrows");
}

/* The same for a function that is a value here: the callee, or an argument. What a closure throws is not looked at. */
static bool value_throws_by_itself(const Flow *f, const AstExpr *e) {
    for (e = plain(e); e && (e->kind == EXPR_OPTIONAL_CHAIN || e->kind == EXPR_FORCE_UNWRAP);) e = plain(e->as.unary.inner);
    if (!e || e->kind == EXPR_CLOSURE) return false;
    const TcSymbol *v = variable(f, e);
    if (v && v->param && v->home == f->body->owner) return false;
    const TcDeclRef *ref = tc_expr_decl(f->ctx, e);
    bool function = e->kind != EXPR_CALL && ref &&
                    (ref->kind == TC_REF_FUNC || ref->kind == TC_REF_METHOD || ref->kind == TC_REF_INIT);
    return !function || declared_to_throw(f, ref);
}

/* Whether a call can throw even if the parameters of the rethrows function around it do not. `value`: the callee, if it
 * is a function value. */
static bool throws_by_itself(const Flow *f, const TcDeclRef *ref, const TcCallEffects *fx, const AstExpr *value) {
    if (!f->body->rethrows || f->body->passes_on || f->body->rethrows_conformance || fx->is_throws != TC_EFFECT_YES) return false;
    if (value) return value_throws_by_itself(f, value);
    if (!fx->only_passes_on) return declared_to_throw(f, ref);
    if (fx->by_default) return true;
    for (uint32_t i = 0; i < fx->given_count; ++i)
        if (value_throws_by_itself(f, fx->given[i])) return true;
    return false;
}

/* Reading a variable or property, or calling through one. */
static void read_storage(Flow *f, const AstExpr *e, const TcDeclRef *ref, const AstExpr *receiver, bool changed) {
    TcCallEffects fx = {.isolation = isolation_of(f, ref)};
    bool member = ref->kind == TC_REF_PROPERTY;
    fx.leaves_actor = leaves(f, &fx.isolation, receiver, member && !ref->is_static);
    if (fx.leaves_actor == TC_EFFECT_YES) fx.leaves_actor = storage_leaves(f, ref, known_type(f, e));
    if (ref->library && ref->is_async) fx.is_async = TC_EFFECT_YES;
    if (!async_let(f, ref, &fx)) {
        const AstAccessor *get = tc_getter(ref->declaration, ref->name);
        if (get && get->is_async) fx.is_async = TC_EFFECT_YES;
        if (get && get->is_throws) {
            bool silent = f->ctx->silent, failed = f->ctx->spec_had_error;
            f->ctx->silent = true;
            TcType *error = get->throws_type ? tc_resolve_ast_type(f->ctx, get->throws_type) : tc_error_existential(f->ctx);
            f->ctx->silent = silent;
            f->ctx->spec_had_error = failed;
            fx.is_throws = TC_EFFECT_YES;
            fx.error_type = error && error->kind != TC_TY_ERROR ? error : NULL;
        }
    }
    keep_effects(f, e, fx);
    if (changed) {
        /* Only the actor itself can change its state, awaited or not. */
        if (ref->declaration && fx.leaves_actor == TC_EFFECT_YES && keeps_out(f, e, ref, &fx.isolation))
            tc_diag_emit(f->ctx, TC_DIAG_ERROR, e->loc, "actor-isolated %s '%.*s' cannot be changed from outside of the actor",
                         member ? "property" : "variable", (int)ref->name.len, ref->name.ptr);
        return;
    }
    check_effects(f, e, ref, &fx, false, throws_by_itself(f, ref, &fx, NULL));
}

/* Captures. */

static bool convention_escapes(const AstAttrList *attrs) {
    for (uint32_t i = 0; i < attrs->count; ++i) {
        if (!sv_eq_cstr(attrs->items[i].name, "@convention")) continue;
        StrView r = attrs->items[i].raw_args;
        if (r.len >= 2 && r.ptr[0] == '(' && r.ptr[r.len - 1] == ')')
            r = sv_make(r.ptr + 1, r.len - 2);
        while (r.len && (r.ptr[0] == ' ' || r.ptr[0] == '\t')) r = sv_make(r.ptr + 1, r.len - 1);
        while (r.len && (r.ptr[r.len - 1] == ' ' || r.ptr[r.len - 1] == '\t')) --r.len;
        if ((r.len >= 1 && r.ptr[0] == 'c' && (r.len == 1 || r.ptr[1] == ',' || r.ptr[1] == ' ' || r.ptr[1] == '\t')) ||
            sv_eq_cstr(r, "thin") || sv_eq_cstr(r, "block"))
            return true;
    }
    return false;
}

/* The function type of a parameter as it is written. */
static bool function_syntax(const AstParam *p, bool *escaping) {
    const AstType *t = p && !p->is_variadic ? p->type : NULL;
    *escaping = p && (has_attribute(&p->attrs, "@escaping") || convention_escapes(&p->attrs));
    for (; t && t->kind == TYPE_ATTRIBUTED; t = t->as.attributed.inner)
        *escaping |= has_attribute(&t->as.attributed.attrs, "@escaping") || convention_escapes(&t->as.attributed.attrs);
    return t && t->kind == TYPE_FUNC;
}

static bool is_nonescaping(const TcSymbol *v) {
    bool escaping;
    return v && v->param && function_syntax(v->param, &escaping) && !escaping;
}

/* The type of the parameter is a generic parameter of the function or of its type, so what it gets can be kept. The library
 * functions that the type checker knows itself, like withoutActuallyEscaping, promise that they do not. */
static bool is_any_value(TcContext *ctx, const TcDeclRef *ref, const AstParam *p) {
    const AstDecl *d = ref ? ref->declaration : NULL;
    const AstType *t = p->type;
    if (!d || !t || t->kind != TYPE_NAMED || t->as.named.base || has_attribute(&d->attrs, "@_semantics")) return false;
    if (d->kind != DECL_FUNC && d->kind != DECL_INIT && d->kind != DECL_SUBSCRIPT) return false;
    const AstGenericClause *own = &d->as.func_decl.generics;
    for (uint32_t i = 0; i < own->param_count; ++i)
        if (sv_eq(own->params[i].name.name, t->as.named.name.name)) return true;
    const TcTypeDef *owner = ref->owner_type && ref->owner_type <= ctx->typedef_count ? &ctx->typedefs[ref->owner_type - 1u] : NULL;
    for (uint32_t i = 0; owner && i < owner->gen_param_count; ++i)
        if (sv_eq(owner->gen_params[i].name, t->as.named.name.name)) return true;
    return false;
}

static bool is_inout(const TcSymbol *v) {
    return v && v->param && tc_written_inout(v->param->type);
}

static void check_capture(Flow *f, const AstExpr *e, const TcSymbol *v) {
    if (!v->is_local || !v->home) return;
    bool sendable = false;
    const AstExpr *escapes = NULL; /* the closure that takes the variable away */
    Body *b = f->body, *taker = NULL;
    for (; b && b->owner != v->home; b = b->outer) {
        if (b->kind == BODY_FUNC || b->kind == BODY_VALUE) return; /* a local function may be called in place */
        if (b->escapes) escapes = b->owner, taker = b;
        sendable |= b->sendable;
    }
    if (!b || (taker && taker->taken == v)) return;
    if (taker && (is_inout(v) || is_nonescaping(v))) taker->taken = v;
    if (escapes && is_inout(v)) {
        tc_diag_emit(f->ctx, TC_DIAG_ERROR, escapes->loc, "escaping closure captures 'inout' parameter '%.*s'",
                     (int)v->name.len, v->name.ptr);
    } else if (escapes && is_nonescaping(v)) {
        tc_diag_emit(f->ctx, TC_DIAG_ERROR, escapes->loc, "escaping closure captures non-escaping parameter '%.*s'",
                     (int)v->name.len, v->name.ptr);
    } else if (sendable && judges_races(f) && !(v->ast_decl && (v->ast_decl->mods & MOD_NONISOLATED))) {
        if (v->ast_decl && v->ast_decl->kind == DECL_VAR && !v->is_wrapped && v->is_mutable)
            tc_diag_emit(f->ctx, TC_DIAG_ERROR, e->loc, "reference to captured var '%.*s' in concurrently-executing code",
                         (int)v->name.len, v->name.ptr);
        else if ((v->param || (v->ast_decl && v->ast_decl->kind == DECL_LET)) &&
                 tc_sendable(f->ctx, f->map, v->type, v->param != NULL) == TC_EFFECT_NO)
            tc_diag_emit(f->ctx, TC_DIAG_ERROR, e->loc,
                         "capture of '%.*s' with non-Sendable type '%s' in a '@Sendable' closure",
                         (int)v->name.len, v->name.ptr, tc_ty_str(f->ctx, v->type));
    }
}

static void check_self_capture(Flow *f, SrcLoc loc) {
    const AstExpr *escapes = NULL;
    bool sendable = false;
    const Body *b = f->body;
    for (; b && b->kind == BODY_CLOSURE; b = b->outer) {
        if (b->self_rebound) return;
        if (b->escapes) escapes = b->owner;
        sendable |= b->sendable;
    }
    uint32_t type = f->types ? f->types->type : TC_NO_INDEX;
    if (sendable && judges_races(f) && b && b->kind == BODY_FUNC && !b->self_type && !b->self_rebound && type < f->ctx->typedef_count &&
        f->ctx->typedefs[type].kind != TC_NOM_PROTOCOL) {
        TcType *self = tc_build_owner_self_type(f->ctx, &f->ctx->typedefs[type], type);
        if (tc_sendable(f->ctx, f->map, self, false) == TC_EFFECT_NO)
            tc_diag_emit(f->ctx, TC_DIAG_ERROR, loc, "capture of 'self' with non-Sendable type '%s' in a '@Sendable' closure",
                         tc_ty_str(f->ctx, self));
    }
    if (escapes && b && b->kind == BODY_FUNC && b->self_inout)
        tc_diag_emit(f->ctx, TC_DIAG_ERROR, escapes->loc, "escaping closure captures mutating 'self' parameter");
}

/* Ownership. */

static bool is_copyable_name(const AstType *t) {
    while (t && t->kind == TYPE_ATTRIBUTED) t = t->as.attributed.inner;
    if (!t || t->kind != TYPE_NAMED || !sv_eq_cstr(t->as.named.name.name, "Copyable")) return false;
    const AstType *base = t->as.named.base;
    while (base && base->kind == TYPE_ATTRIBUTED) base = base->as.attributed.inner;
    if (!base) return true;
    return base->kind == TYPE_NAMED && !base->as.named.base && sv_eq_cstr(base->as.named.name.name, "Swift");
}

static bool suppresses_copyable(AstType *const *types, uint32_t count) {
    for (uint32_t i = 0; i < count; ++i) {
        const AstType *t = types[i];
        while (t && t->kind == TYPE_ATTRIBUTED) t = t->as.attributed.inner;
        if (!t) continue;
        if (t->kind == TYPE_COMPOSITION && suppresses_copyable(t->as.comp.types, t->as.comp.type_count)) return true;
        if (t->kind == TYPE_SUPPRESSED && is_copyable_name(t->as.unary.inner)) return true;
    }
    return false;
}

static bool is_noncopyable(const Flow *f, TcType *t) {
    t = t ? tc_unwrap_alias(f->ctx, tc_resolve(f->ctx, t)) : NULL;
    if (!t || t->kind != TC_TY_NOMINAL || t->as.nominal.type_def_idx >= f->ctx->typedef_count) return false;
    const TcTypeDef *td = &f->ctx->typedefs[t->as.nominal.type_def_idx];
    const AstDecl *d = td->ast_decl;
    if (!d || (d->kind != DECL_STRUCT && d->kind != DECL_ENUM) || td->gen_param_count) return false;
    return suppresses_copyable(d->as.type_decl.inherits, d->as.type_decl.inherit_count);
}

static const Ended *last_end(const Flow *f, const TcSymbol *v) {
    const Ended *x = f->ended;
    while (x && x->symbol != v) x = x->next;
    return x;
}

static void note_end(Flow *f, const TcSymbol *v, bool alive) {
    if (!v || !v->is_local) return;
    Ended *x = ARENA_ALLOC(&f->ctx->arena, Ended);
    *x = (Ended){f->ended, v, alive};
    f->ended = x;
}

static void end_value(Flow *f, const AstExpr *e) {
    const TcSymbol *v = variable(f, plain(e));
    if (v && is_noncopyable(f, v->type)) note_end(f, v, false);
}

/* What ends on one path only is not reported after it, and a value given
 * on one path may be there. */
static void leave_branch(Flow *f, Ended *before) {
    Ended *inside = f->ended;
    f->ended = before;
    for (; inside != before; inside = inside->next)
        if (inside->alive) note_end(f, inside->symbol, true);
}

static void check_end(Flow *f, const TcSymbol *v) {
    const Ended *x = last_end(f, v);
    if (!x || x->alive) return;
    SrcLoc loc = v->param ? v->param->name.loc : v->loc;
    if (!loc.line) return;
    tc_diag_emit(f->ctx, TC_DIAG_ERROR, loc, "'%.*s' used after consume", (int)v->name.len, v->name.ptr);
    note_end(f, v, true); /* once is enough */
}

/* Names and members. */

/* A global whose setter other files do not see: outside of a type `private` is the file. A member is judged in typecheck_place.c. */
static void check_global_setter(Flow *f, const AstExpr *e, const TcDeclRef *ref) {
    const AstDecl *d = ref->declaration;
    uint32_t owner, file;
    if (!d || d->kind != DECL_VAR || !(d->mods & (MOD_PRIVATE_SET | MOD_FILEPRIV_SET)) ||
        !tc_declared_in(f->map, d, &owner, &file) || owner != TC_NO_INDEX || file == f->file) return;
    tc_diag_emit(f->ctx, TC_DIAG_ERROR, e->loc, "cannot assign to value: '%.*s' setter is inaccessible", (int)ref->name.len, ref->name.ptr);
}

static void use_name(Flow *f, const AstExpr *e, bool callee, bool changed) {
    const TcDeclRef *ref = tc_expr_decl(f->ctx, e);
    if (!ref) return;
    if (ref->kind == TC_REF_VAR && ref->binding) {
        check_capture(f, e, ref->binding);
        if (!changed) check_end(f, ref->binding);
    }
    if (ref->kind == TC_REF_VAR && changed) check_global_setter(f, e, ref);
    bool of_self = (ref->kind == TC_REF_PROPERTY || ref->kind == TC_REF_METHOD) && !ref->is_static;
    if (of_self) check_self_capture(f, e->loc);
    if (ref->kind == TC_REF_VAR || ref->kind == TC_REF_PROPERTY) read_storage(f, e, ref, NULL, changed);
    (void)callee;
}

/* The target of an assignment, an inout argument or the receiver of a
 * mutating method. Only its outermost names are changed. */
static void change(Flow *f, const AstExpr *e) {
    const AstExpr *t = plain(e);
    if (!t) return;
    if (t->kind == EXPR_TUPLE) {                                 /* `(a, b) = (b, a)` */
        for (uint32_t i = 0; i < t->as.tuple.elem_count; ++i) change(f, t->as.tuple.elems[i].value);
        return;
    }
    const TcDeclRef *ref = tc_expr_decl(f->ctx, t);
    if (t->kind == EXPR_IDENT) {
        use_name(f, t, false, true);
    } else if (t->kind == EXPR_MEMBER && ref && ref->kind == TC_REF_PROPERTY) {
        const TcType *base = known_type(f, t->as.member.base);
        bool value = base && base->kind == TC_TY_NOMINAL && base->as.nominal.type_def_idx < f->ctx->typedef_count &&
                     tc_is_value_type_def(&f->ctx->typedefs[base->as.nominal.type_def_idx]);
        if (value) change(f, t->as.member.base);
        else tc_walk_expr(&f->walker, t->as.member.base);
        read_storage(f, t, ref, t->as.member.base, true);
    } else {
        tc_walk_expr(&f->walker, t);
        if (t->kind == EXPR_MEMBER && ref && ref->kind == TC_REF_VAR) check_global_setter(f, t, ref);      /* `Module.name` */
    }
}

/* Closures. */

/* What a call refers to, or what all overloads that it can mean have in common. */
static const TcDeclRef *called(const Flow *f, const AstExpr *call) {
    const TcDeclRef *ref = call ? tc_expr_decl(f->ctx, call) : NULL;
    const TcExprMapSlot *slot = call && !ref ? tc_expr_slot(f->ctx, call) : NULL;
    return slot ? slot->family : ref;
}

/* `sending` in front of the type of a parameter. */
static bool takes_over(const AstParam *p) {
    for (const AstType *w = p ? p->type : NULL; w && w->kind == TYPE_ATTRIBUTED; w = w->as.attributed.inner)
        if (ast_has_specifier(w, "sending")) return true;
    return false;
}

static bool inherits_actor_context(const AstParam *p) {
    if (!p) return false;
    if (has_attribute(&p->attrs, "@_inheritActorContext")) return true;
    for (const AstType *w = p->type; w && w->kind == TYPE_ATTRIBUTED; w = w->as.attributed.inner)
        if (has_attribute(&w->as.attributed.attrs, "@_inheritActorContext")) return true;
    return false;
}

/* Declarations marked `@preconcurrency`, and every C / Objective-C declaration from a Clang header. */
static bool is_preconcurrency_callee(const Flow *f, const TcDeclRef *callee) {
    if (!callee || !callee->declaration) return false;
    if (has_attribute(&callee->declaration->attrs, "@preconcurrency")) return true;
    if (callee->origin != TC_ORIGIN_IMAGE || !f->ctx->opts.image) return false;
    SdkDeclId id = sdk_decl_of_ast(f->ctx->opts.image, callee->declaration);
    SdkDecl d;
    return id != SDK_NONE && sdk_decl(f->ctx->opts.image, id, &d) && (d.flags & SDK_DECL_FROM_CLANG);
}

static bool library_takes_over(const Flow *f, const TcDeclRef *ref) {
    if (ref->origin != TC_ORIGIN_SDK || !f->ctx->opts.sdk_v2) return true; /* not known */
    bool function = ref->kind == TC_REF_FUNC || (ref->kind == TC_REF_OPERATOR && !ref->owner_name.len);
    uint32_t types = function ? ((const SdkV2Func *)ref->library)->param_types_off
                              : ((const SdkV2Member *)ref->library)->param_types_off;
    return strstr(sdk_v2_str(f->ctx->opts.sdk_v2, types), "sending ") != NULL;
}

bool tc_is_for_main_queue(const AstExpr *call) {
    static const char *const names[] = {"async", "asyncAfter", "sync", "asyncAndWait", "asyncUnsafe"};
    const AstExpr *method = call && call->kind == EXPR_CALL ? call->as.call.callee : NULL;
    const AstExpr *queue = method && method->kind == EXPR_MEMBER ? method->as.member.base : NULL;
    const AstExpr *type = queue && queue->kind == EXPR_MEMBER ? queue->as.member.base : NULL;
    if (!type || !sv_eq_cstr(queue->as.member.member.name, "main")) return false;
    if (type->kind != EXPR_IDENT && type->kind != EXPR_MEMBER) return false;
    if (!sv_eq_cstr(type->kind == EXPR_IDENT ? type->as.ident.name : type->as.member.member.name, "DispatchQueue")) return false;
    for (size_t i = 0; i < sizeof names / sizeof *names; ++i)
        if (sv_eq_cstr(method->as.member.member.name, names[i])) return true;
    return false;
}

/* A closure runs where the code around it does, unless it is made to go elsewhere: as a Sendable
 * function, or as an argument that the callee takes over. */
static TcIsolation closure_isolation(Flow *f, const AstExpr *e, const TcType *fn, const AstExpr *call,
                                     const AstParam *parameter) {
    TcIsolation unknown = {.kind = TC_ISOLATION_UNKNOWN}, none = {.kind = TC_ISOLATION_NONE}, written;
    if (tc_written_isolation(f->ctx, &e->as.closure.attrs, 0, &written)) return written;
    if (!fn || fn->kind != TC_TY_FUNC) return unknown;
    for (uint32_t i = 0; i < fn->as.func.param_count; ++i) {
        /* Its parameter may be declared `isolated`, which a type does not keep. */
        if (fn->as.func.params[i].facts.isolated) return unknown;
        const TcType *p = tc_resolve(f->ctx, fn->as.func.params[i].type);
        if (p->kind == TC_TY_ERROR || (p->kind == TC_TY_NOMINAL &&
            tc_is_actor_type(f->ctx, p->as.nominal.type_def_idx))) return unknown;
    }
    if (fn->as.func.is_main_actor || fn->as.func.global_actor) return isolation_of_value(f, fn);
    if (fn->as.func.is_caller_isolated) return f->body->isolation;
    if (tc_is_for_main_queue(call)) return (TcIsolation){.kind = TC_ISOLATION_GLOBAL_ACTOR, .actor = tc_main_actor(f->ctx)};
    const TcDeclRef *ref = called(f, call);
    if (inherits_actor_context(parameter)) return f->body->isolation;
    if (ref && ref->library && !ref->declaration) {
        if (sv_eq_cstr(ref->owner_module, "_Concurrency")) {
            if (ref->kind == TC_REF_INIT && sv_eq_cstr(ref->owner_name, "Task")) return f->body->isolation;
            if (sv_eq_cstr(ref->name, "detached") || sv_starts_with_cstr(ref->name, "addTask")) return none;
        }
        return fn->as.func.is_isolated_any || fn->as.func.is_sendable || library_takes_over(f, ref) ? unknown
             : f->body->isolation;
    }
    if (fn->as.func.is_sendable || takes_over(parameter)) return ref && !ref->declaration ? unknown : none;
    return ref || !call ? f->body->isolation : unknown;
}

static void check_thrown_type(Flow *f, const AstType *t);

/* `{ a, b in ... }` for a function that takes one pair: only the argument of a call takes the pair apart. */
static void check_pair(Flow *f, const AstExpr *e, const TcType *fn) {
    if (fn->kind != TC_TY_FUNC || fn->as.func.param_count != 1 || tc_closure_takes(e) < 2) return;
    TcType *pair = fn->as.func.params[0].type;
    if (tc_unwrap_alias(f->ctx, tc_resolve(f->ctx, pair))->kind != TC_TY_TUPLE) return;
    const SrcLoc at = e->as.closure.params_at.line ? e->as.closure.params_at : e->loc;
    tc_diag_emit(f->ctx, TC_DIAG_ERROR, at, "closure tuple parameter '%s' does not support destructuring%s",
                 tc_ty_str(f->ctx, pair), e->as.closure.param_count ? "" : " with implicit parameters");
}

static void check_closure(Flow *f, const AstExpr *e, const AstExpr *call, const AstParam *parameter, bool escapes) {
    const TcType *fn = known_type(f, e);
    if (!fn) return; /* not checked */
    if (f->given != e && !e->as.closure.fills_wrapper && (!call || (parameter && tc_written_autoclosure(parameter->type)))) check_pair(f, e, fn);
    TcContext *ctx = f->ctx;
    Body b = {.outer = f->body, .owner = e, .kind = BODY_CLOSURE, .async = TC_EFFECT_YES, .throws = TC_EFFECT_YES,
              .escapes = escapes};
    for (uint32_t i = 0; i < e->as.closure.capture_count; ++i) {
        const AstCaptureItem *c = &e->as.closure.captures[i];
        if (c->init) tc_walk_expr(&f->walker, c->init);
        if (sv_eq_cstr(c->name.name, "self")) b.self_rebound = true;
    }
    b.isolation = closure_isolation(f, e, fn, call, parameter);
    b.runs_async = fn->kind == TC_TY_FUNC && fn->as.func.is_async;
    b.older = f->body->older && f->body->kind != BODY_FUNC;
    /* On the actor of the code around it, a closure cannot run at the same time. */
    const TcDeclRef *callee = called(f, call);
    bool pre = is_preconcurrency_callee(f, callee);
    bool inherits = inherits_actor_context(parameter) ||
                    (b.isolation.kind == TC_ISOLATION_GLOBAL_ACTOR && tc_same_actor(&b.isolation, &f->body->isolation));
    b.older |= pre;
    b.sendable = fn->kind == TC_TY_FUNC && fn->as.func.is_sendable && !fn->as.func.is_main_actor &&
                 !fn->as.func.global_actor && !inherits && !pre &&
                 /* The table does not say which functions of the library are @preconcurrency. */
                 !(callee && callee->library && !callee->declaration);
    if (e->as.closure.throws_type) {
        bool silent = ctx->silent, failed = ctx->spec_had_error;
        ctx->silent = true;
        b.error = tc_resolve(ctx, tc_resolve_ast_type(ctx, e->as.closure.throws_type));
        ctx->silent = silent;
        ctx->spec_had_error = failed;
        check_thrown_type(f, e->as.closure.throws_type);
    } else if (fn->kind == TC_TY_FUNC && fn->as.func.is_throws && fn->as.func.thrown) {
        b.error = tc_resolve(ctx, fn->as.func.thrown);
    }
    if (b.error && b.error->kind == TC_TY_GEN_PARAM) b.error = NULL;
    Ended *before = f->ended;
    f->body = &b;
    walk_whole_body(f, e->as.closure.body, e->as.closure.body_count, e);
    f->body = b.outer;
    leave_branch(f, before);
}

static void walk_argument(Flow *f, const AstExpr *e) {
    f->given = plain(e);
    tc_walk_expr(&f->walker, e);
}

/* Calls. */

/* A function of a global actor can only become a plain synchronous one where that actor runs, and
 * never a Sendable one. */
static void check_lost_actor(Flow *f, const AstExpr *value, const TcType *want) {
    if (want && want->kind == TC_TY_OPTIONAL) want = tc_unwrap_alias(f->ctx, tc_resolve(f->ctx, want->as.inner));
    if (!judges_races(f) || !want || want->kind != TC_TY_FUNC || want->as.func.is_async || want->as.func.is_isolated_any ||
        want->as.func.is_main_actor || want->as.func.global_actor) return;
    const TcSymbol *v = want->as.func.is_sendable ? variable(f, plain(value)) : NULL;
    if (v && v->param && tc_sendable(f->ctx, f->map, v->type, true) == TC_EFFECT_NO) {
        tc_diag_emit(f->ctx, TC_DIAG_ERROR, value->loc,
                     "using non-Sendable parameter '%.*s' in a context expecting a '@Sendable' closure",
                     (int)v->name.len, v->name.ptr);
        return;
    }
    TcIsolation from = {.kind = TC_ISOLATION_UNKNOWN};
    if (value->kind == EXPR_CLOSURE) (void)tc_written_isolation(f->ctx, &value->as.closure.attrs, 0, &from);
    else from = isolation_of_value(f, known_type(f, value));
    if (from.kind != TC_ISOLATION_GLOBAL_ACTOR || f->body->isolation.kind == TC_ISOLATION_UNKNOWN) return;
    if (tc_same_actor(&from, &f->body->isolation) && !want->as.func.is_sendable) return;
    tc_diag_emit(f->ctx, TC_DIAG_ERROR, value->loc, "converting function value to type '%s' loses global actor '%s'",
                 tc_ty_str(f->ctx, want), tc_ty_str(f->ctx, from.actor));
}

static const AstParam *source_param(const TcCallResolution *r, uint32_t argument) {
    const AstDecl *d = r ? r->declaration : NULL;
    if (!d || argument >= r->argument_count ||
        (d->kind != DECL_FUNC && d->kind != DECL_INIT && d->kind != DECL_SUBSCRIPT)) return NULL;
    uint32_t p = r->argument_to_parameter[argument];
    return p < d->as.func_decl.param_count ? &d->as.func_decl.params[p] : NULL;
}

static bool names_variable(const Flow *f, const AstExpr *e, const TcSymbol *v);

typedef struct FindName {
    const Flow *f;
    const TcSymbol *symbol;
    bool found;
} FindName;

static bool find_name(void *data, const AstExpr *e) {
    FindName *n = data;
    if (variable(n->f, e) == n->symbol) n->found = true;
    return !n->found;
}

static bool names_variable(const Flow *f, const AstExpr *e, const TcSymbol *v) {
    FindName n = {f, v, false};
    TcWalker w = {.data = &n, .made = f->ctx, .enter_expr = find_name};
    tc_walk_expr(&w, e);
    return n.found;
}

static const AstExpr *inout_operand(const AstExpr *e) {
    if (e && e->kind == EXPR_INOUT) return plain(e->as.unary.inner);
    if (e && e->kind == EXPR_PREFIX && sv_eq_cstr(e->as.op_expr.op, "&")) return plain(e->as.op_expr.rhs);
    return NULL;
}

/* A variable passed inout or changed by its method cannot be used by a
 * closure that runs during the call, nor passed a second time. */
static void check_exclusive(Flow *f, const AstExpr *e, const TcSymbol *held, uint32_t first, const AstExpr *const *args,
                            const bool *in_place, uint32_t count) {
    if (!held || !held->is_local || !held->home || f->ctx->opts.flow_elsewhere) return;
    for (uint32_t i = first; i < count; ++i) {
        const AstExpr *second = inout_operand(args[i]);
        if (second && variable(f, second) == held)
            tc_diag_emit(f->ctx, TC_DIAG_ERROR, args[i]->loc, "inout arguments are not allowed to alias each other");
    }
    for (uint32_t i = 0; i < count; ++i)
        if (args[i]->kind == EXPR_CLOSURE && in_place[i] && names_variable(f, args[i], held)) {
            tc_diag_emit(f->ctx, TC_DIAG_ERROR, e->loc,
                         "overlapping accesses to '%.*s', but modification requires exclusive access; "
                         "consider copying to a local variable", (int)held->name.len, held->name.ptr);
            return;
        }
}

/* `noasync` among the arguments of @available, outside of its message. */
static bool is_noasync(StrView args) {
    bool text = false;
    for (uint32_t i = 0; i < args.len; ++i) {
        if (args.ptr[i] == '\\' && text) ++i;
        else if (args.ptr[i] == '"') text = !text;
        else if (!text && args.len - i >= 7 && !memcmp(args.ptr + i, "noasync", 7)) return true;
    }
    return false;
}

/* A library function with a parameter of its receiver's generic type, such
 * as the element of an array, keeps the function that is passed. */
static bool fills_generic(const Flow *f, const AstExpr *receiver, TcType *want) {
    const TcType *t = receiver ? known_type(f, receiver) : NULL;
    if (!t) return false;
    if (t->kind == TC_TY_ARRAY || t->kind == TC_TY_SET) return tc_type_same(f->ctx, t->as.inner, want);
    if (t->kind == TC_TY_DICT) return tc_type_same(f->ctx, t->as.dict.val, want);
    for (uint32_t i = 0; t->kind == TC_TY_NOMINAL && i < t->as.nominal.type_arg_count; ++i)
        if (tc_type_same(f->ctx, t->as.nominal.type_args[i], want)) return true;
    return false;
}

/* Whether what `ref` names belongs to an actor, seen from here. */
static bool is_actor_state(Flow *f, const AstExpr *e, const TcDeclRef *ref) {
    bool stored = ref && (ref->kind == TC_REF_PROPERTY || ref->kind == TC_REF_VAR);
    if (!stored && !(ref && (ref->kind == TC_REF_SUBSCRIPT || ref->kind == TC_REF_FUNC))) return false;
    if (!ref->declaration && !ref->library) return false;
    TcIsolation at = isolation_of(f, ref);
    if (at.kind != TC_ISOLATION_ACTOR && at.kind != TC_ISOLATION_GLOBAL_ACTOR) return false;
    return !stored || storage_leaves(f, ref, known_type(f, e)) != TC_EFFECT_NO;
}

static bool holds_value(const Flow *f, const AstExpr *e) {
    const TcType *t = known_type(f, e);
    if (!t || t->kind != TC_TY_NOMINAL) return true;
    return t->as.nominal.type_def_idx < f->ctx->typedef_count && tc_is_value_type_def(&f->ctx->typedefs[t->as.nominal.type_def_idx]);
}

/* The state of an actor in the place `e`, which an asynchronous call would change while the actor is free to run
 * something else. As in the stock compiler, only a name and a member or subscript of a name (or of self) count: what
 * lies between those and the whole place, an index, `!`, `?` or another object, does not matter, nor does what an index
 * of such a member reads. `indexed`: an index was passed on the way. */
static const TcDeclRef *actor_state(Flow *f, const AstExpr *e, bool *indexed) {
    const TcDeclRef *call = NULL;
    for (e = plain(e); e;) {
        const TcDeclRef *ref = tc_expr_decl(f->ctx, e);
        if (!ref) ref = call; /* the call says what its callee is */
        call = NULL;
        switch (e->kind) {
            case EXPR_IDENT:
                return is_actor_state(f, e, ref) ? ref : NULL;
            case EXPR_MEMBER: case EXPR_SUBSCRIPT: {
                const AstExpr *base = plain(e->kind == EXPR_MEMBER ? e->as.member.base : e->as.call.callee);
                bool lookup = ref && ref->kind != TC_REF_TUPLE_ELEMENT;
                const TcSymbol *v = base && base->kind == EXPR_IDENT ? variable(f, base) : NULL;
                /* An object, or a value that its member leaves alone, is read from a variable first: that is no plain name
                 * any more. */
                bool read = v && v->is_mutable && !v->param &&
                            (!holds_value(f, base) || (lookup && tc_sets_elsewhere(ref->declaration, ref->name)));
                if (lookup && base && (is_self(base) || (v && !read))) {
                    if (is_actor_state(f, e, ref)) return ref;
                    if (e->kind == EXPR_MEMBER || is_self(base) || v->is_local || !v->is_mutable) return NULL;
                }
                *indexed |= e->kind == EXPR_SUBSCRIPT;
                e = base;
                break;
            }
            case EXPR_FORCE_UNWRAP: case EXPR_OPTIONAL_CHAIN:
                e = plain(e->as.unary.inner);
                break;
            case EXPR_CALL: /* a global function that belongs to the actor counts as its state */
                call = ref;
                e = plain(e->as.call.callee);
                break;
            default:
                return NULL;
        }
    }
    return NULL;
}

/* `changes`: the call is a mutating method, `held` what it changes. */
static void check_lent_state(Flow *f, const AstExpr *held, const TcCallEffects *fx, bool changes) {
    if (!held || fx->is_async != TC_EFFECT_YES) return;
    bool indexed = false;
    const TcDeclRef *state = actor_state(f, held, &indexed);
    if (!state || (changes && indexed && !races_are_errors(f))) return; /* only a warning there */
    if (changes)
        tc_diag_emit(f->ctx, TC_DIAG_ERROR, held->loc, "cannot call mutating async function on actor-isolated '%.*s'",
                     (int)state->name.len, state->name.ptr);
    else
        tc_diag_emit(f->ctx, TC_DIAG_ERROR, held->loc, "actor-isolated '%.*s' cannot be passed 'inout' to 'async' function call",
                     (int)state->name.len, state->name.ptr);
}

/* `Type.method(label:)` names a function and calls nothing. */
static bool is_compound_name(const AstExpr *e) {
    return e->kind == EXPR_CALL && e->as.call.arg_count && !e->as.call.args[0].value;
}

static bool is_autoclosure_arg(const TcCallResolution *r, uint32_t argument) {
    const AstParam *p = source_param(r, argument);
    if (p) return tc_written_autoclosure(p->type);
    if (!r || !r->parameter_autoclosure || argument >= r->argument_count) return false;
    uint32_t at = r->argument_to_parameter[argument];
    return at < r->parameter_count && r->parameter_autoclosure[at];
}

/* The argument for the parameter that says on which actor a function runs. */
static const AstExpr *actor_argument(const TcCallResolution *r, const TcDeclRef *ref, const TcType *fn,
                                     const AstExpr *const *args, uint32_t count) {
    if (fn) {
        for (uint32_t i = 0; fn->kind == TC_TY_FUNC && i < fn->as.func.param_count && i < count; ++i)
            if (fn->as.func.params[i].facts.isolated) return args[i];
        return NULL;
    }
    const AstParam *p = ref->declaration ? tc_isolated_parameter(ref->declaration) : NULL;
    for (uint32_t i = 0; p && i < count; ++i)
        if (source_param(r, i) == p) return args[i];
    return NULL;
}

static const AstType *without_attributes(const AstType *t) {
    while (t && t->kind == TYPE_ATTRIBUTED) t = t->as.attributed.inner;
    return t;
}

static bool may_throw_inside(const AstType *param) {
    const AstType *t = without_attributes(param);
    return tc_written_autoclosure(param) && t && t->kind == TYPE_FUNC && t->as.func.is_throws;
}

static bool is_pound_isolation(const AstExpr *e) {
    e = plain(e);
    return e && e->kind == EXPR_POUND_EXPR && sv_eq_cstr(e->as.pound.name, "#isolation");
}

static bool is_global_actor_shared(Flow *f, const AstExpr *e, TcIsolation *out) {
    e = plain(e);
    if (!e) return false;
    StrView member = e->kind == EXPR_MEMBER ? e->as.member.member.name
                   : e->kind == EXPR_IMPLICIT_MEMBER ? e->as.ident.name : sv_empty();
    if (!sv_eq_cstr(member, "shared")) return false;
    const TcType *t = known_type(f, e);
    if (!t || t->kind != TC_TY_NOMINAL || t->as.nominal.type_def_idx >= f->ctx->typedef_count) return false;
    const TcTypeDef *td = &f->ctx->typedefs[t->as.nominal.type_def_idx];
    if (tc_names_main_actor(td->name)) {
        *out = (TcIsolation){.kind = TC_ISOLATION_GLOBAL_ACTOR, .actor = tc_main_actor(f->ctx)};
        return true;
    }
    if (td->ast_decl && td->ast_decl->kind != DECL_TYPEALIAS && has_attribute(&td->ast_decl->attrs, "@globalActor")) {
        *out = (TcIsolation){.kind = TC_ISOLATION_GLOBAL_ACTOR, .actor = (TcType *)t};
        return true;
    }
    return false;
}

static void check_call(Flow *f, const AstExpr *e) {
    TcContext *ctx = f->ctx;
    const AstExpr *callee = e->as.call.callee, *receiver = NULL;
    const TcDeclRef *ref = tc_expr_decl(ctx, e), *named = callee ? tc_expr_decl(ctx, callee) : NULL;
    const TcCallResolution *r = tc_resolved_call(ctx, e);
    const TcExprMapSlot *slot = tc_expr_slot(ctx, e);
    TcCallEffects fx = slot && slot->effects ? *slot->effects : (TcCallEffects){0};
    bool subscript = e->kind == EXPR_SUBSCRIPT;
    bool stored = named && (named->kind == TC_REF_VAR || named->kind == TC_REF_PROPERTY);
    /* As in `f?()` and `list[0]()`. */
    const TcType *fn = !subscript && callee && callee->kind != EXPR_IDENT && callee->kind != EXPR_MEMBER &&
                       callee->kind != EXPR_IMPLICIT_MEMBER ? function_value(f, callee) : NULL;
    bool computed = fn && fn->kind == TC_TY_FUNC;
    bool consuming = ref && ref->declaration && ref->kind == TC_REF_METHOD && (ref->declaration->mods & MOD_CONSUMING);
    /* An instance that is called: its method callAsFunction runs. */
    bool callable = stored && !computed && !subscript && ref && ref->kind == TC_REF_METHOD;
    bool by_value = computed || (stored && !subscript && !callable);

    /* What is called. */
    if (subscript) {
        receiver = callee;
        tc_walk_expr(&f->walker, callee);
    } else if (callee && callee->kind == EXPR_MEMBER) {
        receiver = callee->as.member.base;
        if (ref && ref->is_mutating && ref->kind == TC_REF_METHOD) change(f, receiver);
        else tc_walk_expr(&f->walker, receiver);
        if (stored) read_storage(f, callee, named, receiver, false);
    } else if (callee && callee->kind == EXPR_IDENT) {
        use_name(f, callee, true, false);
    } else if (callee && callee->kind == EXPR_CLOSURE) {
        check_closure(f, callee, NULL, NULL, false);
    } else if (callee && callee->kind != EXPR_IMPLICIT_MEMBER) {
        tc_walk_expr(&f->walker, callee);
    }

    if (callable) receiver = callee;
    /* Its arguments. */
    uint32_t n = e->as.call.arg_count, count = n + e->as.call.trailer_count;
    const AstExpr **args = count ? ARENA_ALLOC_N(&ctx->arena, const AstExpr *, count) : NULL;
    bool *in_place = count ? ARENA_ALLOC_N(&ctx->arena, bool, count) : NULL;
    for (uint32_t i = 0; i < count; ++i) {
        args[i] = i < n ? e->as.call.args[i].value : e->as.call.trailers[i - n].closure;
        const AstExpr *held = inout_operand(args[i]);
        TcType *want = r && i < r->argument_count ? tc_call_argument_type(ctx, e, i) : NULL;
        want = want ? tc_unwrap_alias(ctx, tc_resolve(ctx, want)) : NULL;
        bool function = want && want->kind == TC_TY_FUNC;
        const AstParam *p = source_param(r, i);
        bool escaping = false, written = p && function_syntax(p, &escaping);
        in_place[i] = function && !want->as.func.is_escaping && (written ? !escaping : !p && ref && ref->library);
        if (p && written && !is_preconcurrency_callee(f, ref))
            check_lost_actor(f, args[i], want);
        const AstExpr *arg_plain = plain(args[i]);
        if (held) {
            change(f, held);
        } else if (arg_plain && arg_plain->kind == EXPR_CLOSURE) {
            bool kept = function && (written ? escaping : want->as.func.is_escaping ||
                                     (!p && ref && !ref->declaration && fills_generic(f, receiver, want)));
            /* Undecided overloads differ in other parameters. */
            const TcType *own = !ref && called(f, e) ? known_type(f, arg_plain) : NULL;
            if (own && own->kind == TC_TY_FUNC) kept = own->as.func.is_escaping;
            check_closure(f, arg_plain, e, p, kept);
        } else {
            /* What an autoclosure throws leaves the closure, and it runs on the actor of its parameter type. */
            Handler *around = f->body->handler, off = {.outer = around, .keeps_all = true};
            if (p && may_throw_inside(p->type)) f->body->handler = &off;
            Body *prev = f->body, ac = *prev;
            if (is_autoclosure_arg(r, i) && function) {
                ac.runs_async = want->as.func.is_async;
                if (p && (want->as.func.is_main_actor || want->as.func.global_actor ||
                    (want->as.func.is_sendable && !inherits_actor_context(p)))) {
                    ac.outer = prev;
                    ac.kind = BODY_CLOSURE;
                    ac.owner = args[i];
                    ac.escapes = false;
                    ac.sendable = false;
                    if (want->as.func.is_main_actor || want->as.func.global_actor)
                        ac.isolation = isolation_of_value(f, want);
                    else {
                        ac.isolation = (TcIsolation){.kind = TC_ISOLATION_NONE};
                        ac.older |= is_preconcurrency_callee(f, ref);
                    }
                }
                f->body = &ac;
            }
            walk_argument(f, args[i]);
            f->body = prev;
            f->body->handler = around;
            const TcSymbol *v = variable(f, plain(args[i]));
            if (function && written && escaping && is_nonescaping(v))
                tc_diag_emit(ctx, TC_DIAG_ERROR, args[i]->loc,
                             "passing non-escaping parameter '%.*s' to function expecting an '@escaping' closure",
                             (int)v->name.len, v->name.ptr);
            else if (p && is_nonescaping(v) && is_any_value(ctx, ref, p))
                tc_diag_emit(ctx, TC_DIAG_ERROR, args[i]->loc,
                             "converting non-escaping parameter '%.*s' to generic parameter '%.*s' may allow it to escape",
                             (int)v->name.len, v->name.ptr, (int)p->type->as.named.name.name.len, p->type->as.named.name.name.ptr);
        }
    }
    for (uint32_t i = 0; i < count; ++i) {
        const AstExpr *held = inout_operand(args[i]);
        if (held) check_exclusive(f, e, variable(f, held), i + 1u, args, in_place, count);
        const AstParam *p = source_param(r, i);
        const AstType *t = p ? p->type : NULL;
        if (t && t->kind == TYPE_ATTRIBUTED && ast_has_specifier(t, "consuming")) end_value(f, args[i]);
    }
    if (ref && ref->is_mutating && ref->kind == TC_REF_METHOD && !ref->is_static) {
        const AstExpr *recv = receiver ? plain(receiver) : NULL;
        const TcSymbol *held = recv ? variable(f, recv) : NULL;
        if (held) check_exclusive(f, e, held, count, args, in_place, count);
        if (!f->ctx->opts.flow_elsewhere) {
            bool recv_self = !recv || is_self(recv);
            if (recv_self) {
                const Body *b = f->body;
                for (; b && b->kind == BODY_CLOSURE; b = b->outer)
                    if (b->self_rebound || b->self_type) { b = NULL; break; }
                recv_self = b && b->kind == BODY_FUNC && b->self_inout && !b->self_rebound && !b->self_type;
            }
            if (recv_self || (held && held->is_local && held->home && holds_value(f, recv))) {
                for (uint32_t i = 0; i < count; ++i) {
                    const AstExpr *second = inout_operand(args[i]);
                    bool overlaps = false;
                    while (second && !overlaps) {
                        if (recv_self && is_self(second)) { overlaps = true; break; }
                        if (!recv_self && variable(f, second) == held) { overlaps = true; break; }
                        if (second->kind == EXPR_MEMBER && holds_value(f, second->as.member.base)) {
                            second = plain(second->as.member.base);
                        } else if (second->kind == EXPR_SUBSCRIPT && second->as.call.callee &&
                                   holds_value(f, second->as.call.callee)) {
                            second = plain(second->as.call.callee);
                        } else if ((second->kind == EXPR_FORCE_UNWRAP || second->kind == EXPR_OPTIONAL_CHAIN) &&
                                   holds_value(f, second->as.unary.inner)) {
                            second = plain(second->as.unary.inner);
                        } else if (recv_self && second->kind == EXPR_IDENT) {
                            const TcDeclRef *sref = tc_expr_decl(f->ctx, second);
                            if (sref && sref->kind == TC_REF_PROPERTY && !sref->is_static) overlaps = true;
                            break;
                        } else {
                            break;
                        }
                    }
                    if (overlaps) {
                        StrView name = recv_self ? sv_from_cstr("self") : held->name;
                        tc_diag_emit(f->ctx, TC_DIAG_ERROR, e->loc,
                                     "overlapping accesses to '%.*s', but modification requires exclusive access; "
                                     "consider copying to a local variable", (int)name.len, name.ptr);
                        break;
                    }
                }
            }
        }
    }
    if (consuming && receiver) end_value(f, receiver);

    /* The call itself. */
    if (!ref && stored && !subscript) ref = named;
    if (!ref) return;
    if (f->body->runs_async && ref->declaration && !has_attribute(&ref->declaration->attrs, "@preconcurrency"))
        for (uint32_t i = 0; i < ref->declaration->attrs.count; ++i) {
            const AstAttr *a = &ref->declaration->attrs.items[i];
            if (sv_eq_cstr(a->name, "@available") && is_noasync(a->raw_args))
                tc_diag_emit(ctx, TC_DIAG_ERROR, e->loc, "'%.*s' is unavailable from asynchronous contexts",
                             (int)ref->name.len, ref->name.ptr);
        }
    bool generated = false;
    if (by_value) {
        const TcType *type = function_value(f, callee);
        const AstExpr *actor = type ? actor_argument(r, ref, type, args, count) : NULL;
        fx.isolation = isolation_of_value(f, type);
        TcIsolation shared;
        if (actor && is_pound_isolation(actor)) {
            fx.isolation = (TcIsolation){.kind = TC_ISOLATION_CALLER};
            fx.leaves_actor = TC_EFFECT_NO;
        } else if (actor && is_global_actor_shared(f, actor, &shared)) {
            fx.isolation = shared;
            fx.leaves_actor = leaves(f, &fx.isolation, NULL, false);
        } else {
            if (actor) fx.isolation = (TcIsolation){.kind = TC_ISOLATION_ACTOR, .actor = known_type(f, actor)};
            fx.leaves_actor = actor && !is_self(actor) && !variable(f, plain(actor)) ? TC_EFFECT_UNKNOWN
                            : actor ? leaves(f, &fx.isolation, actor, true)
                            : fx.isolation.kind == TC_ISOLATION_DYNAMIC ? TC_EFFECT_YES
                                                                        : leaves(f, &fx.isolation, NULL, false);
        }
    } else {
        fx.isolation = isolation_of(f, ref);
        bool member = (ref->kind == TC_REF_METHOD || ref->kind == TC_REF_SUBSCRIPT) && !ref->is_static;
        const AstExpr *actor = actor_argument(r, ref, NULL, args, count);
        TcIsolation shared;
        if (actor && is_pound_isolation(actor)) {
            fx.leaves_actor = TC_EFFECT_NO;
        } else if (actor && is_global_actor_shared(f, actor, &shared)) {
            fx.isolation = shared;
            fx.leaves_actor = leaves(f, &fx.isolation, NULL, false);
        } else {
            if (actor && !is_self(actor) && !variable(f, plain(actor))) actor = NULL;
            fx.leaves_actor = actor ? leaves(f, &fx.isolation, actor, true) : leaves(f, &fx.isolation, receiver, member);
        }
        /* Before mode 6 only the default initializer inherits the type's
         * actor. A synthesized memberwise initializer is nonisolated. */
        generated = !races_are_errors(f) && !ref->declaration && !ref->library && ref->kind == TC_REF_INIT &&
                    ref->owner_type && ref->owner_type <= ctx->typedef_count && ctx->typedefs[ref->owner_type - 1u].ast_decl &&
                    (ctx->typedefs[ref->owner_type - 1u].kind != TC_NOM_STRUCT || !(r ? r->parameter_count : count));
        if (generated) {
            fx.isolation = tc_declared_isolation(ctx, f->map, ctx->typedefs[ref->owner_type - 1u].ast_decl);
            fx.leaves_actor = leaves(f, &fx.isolation, NULL, false);
        }
        if (ref->declaration && ref->declaration->kind != DECL_FUNC && ref->declaration->kind != DECL_INIT &&
            ref->declaration->kind != DECL_SUBSCRIPT) {
            fx.isolation.kind = ref->kind == TC_REF_CASE ? TC_ISOLATION_NONE : TC_ISOLATION_UNKNOWN;
            fx.leaves_actor = ref->kind == TC_REF_CASE ? TC_EFFECT_NO : TC_EFFECT_UNKNOWN;
        }
    }
    for (uint32_t i = 0; i < count; ++i) check_lent_state(f, inout_operand(args[i]), &fx, false);
    if (ref->is_mutating && ref->kind == TC_REF_METHOD) check_lent_state(f, receiver, &fx, true);
    keep_effects(f, e, fx);
    check_effects(f, e, ref, &fx, computed || generated,
                  throws_by_itself(f, ref, &fx, by_value ? callee : NULL));
}

/* Expressions. */

static void escape_value(Flow *f, const AstExpr *e, const char *what) {
    const TcSymbol *v = variable(f, plain(e));
    if (is_nonescaping(v) && !f->ctx->opts.flow_elsewhere)       /* the tree says it where the value is converted */
        tc_diag_emit(f->ctx, TC_DIAG_ERROR, e->loc, "%s non-escaping parameter '%.*s'%s", what,
                     (int)v->name.len, v->name.ptr, " may allow it to escape");
}

/* A value that is kept: assigned, returned or bound to a name. */
static void keep_value(Flow *f, const AstExpr *e, const char *what, bool escapes) {
    if (!e) return;
    if (e->kind == EXPR_CLOSURE) {
        check_closure(f, e, NULL, NULL, escapes);
        return;
    }
    tc_walk_expr(&f->walker, e);
    if (what) escape_value(f, e, what);
    end_value(f, e);
}

static void leave_expr(void *data, const AstExpr *e);

static bool enter_expr(void *data, const AstExpr *e) {
    Flow *f = data;
    Body *b = f->body;
    switch (e->kind) {
        case EXPR_TRY: {
            Handler off = {.outer = b->handler, .keeps_all = true};
            if (e->as.try_expr.qualifier.len) b->handler = &off;
            ++b->tries;
            tc_walk_expr(&f->walker, e->as.try_expr.expr);
            --b->tries;
            b->handler = off.outer;
            return false;
        }
        case EXPR_AWAIT:
            ++b->awaits;
            tc_walk_expr(&f->walker, e->as.unary.inner);
            --b->awaits;
            return false;
        case EXPR_CLOSURE:
            check_closure(f, e, NULL, NULL, false);
            return false;
        case EXPR_CALL: case EXPR_SUBSCRIPT:
            if (is_compound_name(e)) tc_walk_expr(&f->walker, e->as.call.callee);
            else check_call(f, e);
            return false;
        case EXPR_IDENT:
            use_name(f, e, false, false);
            return false;
        case EXPR_SELF:
            check_self_capture(f, e->loc);
            return false;
        case EXPR_MEMBER: {
            const TcDeclRef *ref = tc_expr_decl(f->ctx, e);
            tc_walk_expr(&f->walker, e->as.member.base);
            if (ref && (ref->kind == TC_REF_PROPERTY || ref->kind == TC_REF_VAR))
                read_storage(f, e, ref, e->as.member.base, false);
            const TcType *base = known_type(f, e->as.member.base);
            if (ref && ref->kind == TC_REF_METHOD && ref->declaration && ref->is_mutating && !ref->is_static &&
                base && base->kind != TC_TY_METATYPE)
                tc_diag_emit(f->ctx, TC_DIAG_ERROR, e->loc, "cannot reference 'mutating' method as function value");
            return false;
        }
        case EXPR_INOUT: case EXPR_PREFIX: {
            const AstExpr *held = inout_operand(e);
            if (held) change(f, held);
            return !held;
        }
        case EXPR_ASSIGN: {
            const AstExpr *target = plain(e->as.op_expr.lhs);
            bool simple = sv_eq_cstr(e->as.op_expr.op, "=");
            if (!simple && tc_value_left_operand(tc_resolved_overload(f->ctx, e)))
                tc_walk_expr(&f->walker, e->as.op_expr.lhs);
            else change(f, target);
            keep_value(f, e->as.op_expr.rhs,
                       simple && target && target->kind != EXPR_WILDCARD ? "assigning" : NULL, true);
            if (simple) note_end(f, variable(f, target), true);
            else leave_expr(f, e);
            return false;
        }
        case EXPR_CONSUME: {
            const TcSymbol *v = variable(f, plain(e->as.unary.inner));
            tc_walk_expr(&f->walker, e->as.unary.inner);
            note_end(f, v, false);
            return false;
        }
        case EXPR_TERNARY: {
            tc_walk_expr(&f->walker, e->as.ternary.cond);
            Ended *before = f->ended;
            tc_walk_expr(&f->walker, e->as.ternary.then_expr);
            leave_branch(f, before);
            before = f->ended;
            tc_walk_expr(&f->walker, e->as.ternary.else_expr);
            leave_branch(f, before);
            return false;
        }
        case EXPR_BINARY: {
            StrView op = e->as.op_expr.op;
            const bool may_stop = sv_eq_cstr(op, "&&") || sv_eq_cstr(op, "||") || sv_eq_cstr(op, "??");
            walk_argument(f, e->as.op_expr.lhs);
            Ended *before = f->ended;
            if (may_stop) tc_walk_expr(&f->walker, e->as.op_expr.rhs);
            else walk_argument(f, e->as.op_expr.rhs);
            if (may_stop) leave_branch(f, before);
            leave_expr(f, e);
            return false;
        }
        /* Macros see their arguments as syntax, and a key path reads nothing yet. */
        case EXPR_POUND_EXPR:
            if (ast_is_object_literal(e)) return true;
            tc_walk_expr(&f->walker, e->as.pound.expansion);
            return false;
        case EXPR_KEYPATH:
            return false;
        default:
            return true;
    }
}

static void leave_expr(void *data, const AstExpr *e) {
    Flow *f = data;
    if (e->kind != EXPR_BINARY && e->kind != EXPR_PREFIX && e->kind != EXPR_POSTFIX && e->kind != EXPR_ASSIGN) return;
    const TcDeclRef *ref = tc_expr_decl(f->ctx, e);
    const TcExprMapSlot *slot = tc_expr_slot(f->ctx, e);
    if (!ref) return;
    TcCallEffects fx = slot && slot->effects ? *slot->effects : (TcCallEffects){0};
    fx.isolation = isolation_of(f, ref);
    fx.leaves_actor = leaves(f, &fx.isolation, NULL, false);
    const AstExpr *operands[2] = {e->as.op_expr.lhs, e->as.op_expr.rhs};
    const AstDecl *d = ref->declaration;
    for (uint32_t i = 0, p = 0; i < 2 && d && d->kind == DECL_FUNC; ++i)
        if (operands[i] && p < d->as.func_decl.param_count && tc_written_inout(d->as.func_decl.params[p++].type))
            check_lent_state(f, plain(operands[i]), &fx, false);
    keep_effects(f, e, fx);
    check_effects(f, e, ref, &fx, false, throws_by_itself(f, ref, &fx, NULL));
}

/* Statements. */

static void check_jump(Flow *f, const AstStmt *s) {
    const Body *b = f->body;
    bool next = s->kind == STMT_CONTINUE;
    StrView name = s->as.label.name;
    if (!name.len) {
        if (next && !b->loops)
            tc_diag_emit(f->ctx, TC_DIAG_ERROR, s->loc, "'continue' is only allowed inside a loop");
        else if (!next && !b->loops && !b->switches)
            tc_diag_emit(f->ctx, TC_DIAG_ERROR, s->loc, "unlabeled 'break' is only allowed inside a loop or switch, "
                         "a labeled break is required to exit an if or do");
        return;
    }
    const Label *l = b->labels;
    while (l && !sv_eq(l->name, name)) l = l->outer;
    if (!l)
        tc_diag_emit(f->ctx, TC_DIAG_ERROR, s->loc, "cannot find label '%.*s' in scope", (int)name.len, name.ptr);
    else if (next && !l->is_loop)
        tc_diag_emit(f->ctx, TC_DIAG_ERROR, s->loc, "'continue' cannot be used with a non-loop statement");
}

static void walk_conditions(Flow *f, const AstCondition *conds, uint32_t count) {
    for (uint32_t i = 0; i < count; ++i) {
        tc_walk_expr(&f->walker, conds[i].expr);
        tc_walk_pattern(&f->walker, conds[i].pattern);
    }
}

static bool enter_stmt(void *data, const AstStmt *s) {
    Flow *f = data;
    Body *b = f->body;
    Ended *before = f->ended;
    switch (s->kind) {
        case STMT_DO:
            check_do(f, s);
            if (s->as.do_stmt.catch_count) leave_branch(f, before);
            return false;
        case STMT_THROW:
            tc_walk_expr(&f->walker, s->as.expr);
            if (known_type(f, s->as.expr)) {
                TcType *error = known_type(f, s->as.expr);
                raise(f, (Site){.loc = s->loc, .is_throw = true, .certain = !b->passes_on,
                                .error = error->kind == TC_TY_ERROR ? NULL : error}, false);
            }
            return false;
        case STMT_RETURN:
            keep_value(f, s->as.expr, "returning", true);
            return false;
        case STMT_BREAK: case STMT_CONTINUE:
            check_jump(f, s);
            return false;
        case STMT_LABELED: {
            const AstStmt *inner = s->as.labeled.stmt;
            Label l = {b->labels, s->as.labeled.label.name,
                       inner && (inner->kind == STMT_FOR_IN || inner->kind == STMT_WHILE || inner->kind == STMT_REPEAT_WHILE ||
                                 inner->kind == STMT_DO)};
            b->labels = &l;
            tc_walk_stmt(&f->walker, inner);
            b->labels = l.outer;
            return false;
        }
        case STMT_DEFER: {
            /* An error cannot leave it, nor a jump. */
            Body d = *b;
            d.outer = b;
            d.kind = BODY_DEFER;
            d.owner = &d;
            if (d.async == TC_EFFECT_NO) d.async = TC_EFFECT_UNKNOWN;
            d.throws = b->kind == BODY_CLOSURE || b->kind == BODY_TOP ? TC_EFFECT_UNKNOWN : TC_EFFECT_NO;
            d.handler = NULL;
            d.labels = NULL;
            d.loops = d.switches = d.tries = d.awaits = 0;
            f->body = &d;
            walk_body(f, s->as.block.body, s->as.block.body_count);
            f->body = b;
            leave_branch(f, before);
            return false;
        }
        case STMT_IF: case STMT_GUARD:
            walk_conditions(f, s->as.if_stmt.conds, s->as.if_stmt.cond_count);
            before = f->ended;
            walk_body(f, s->as.if_stmt.then_body, s->as.if_stmt.then_count);
            leave_branch(f, before);
            before = f->ended;
            tc_walk_stmt(&f->walker, s->as.if_stmt.else_if);
            walk_body(f, s->as.if_stmt.else_body, s->as.if_stmt.else_count);
            leave_branch(f, before);
            return false;
        case STMT_SWITCH:
            tc_walk_expr(&f->walker, s->as.switch_stmt.subject);
            ++b->switches;
            for (uint32_t i = 0; i < s->as.switch_stmt.case_count; ++i) {
                const AstSwitchCase *c = &s->as.switch_stmt.cases[i];
                if (c->if_config || c->directive) continue;
                before = f->ended;
                for (uint32_t k = 0; k < c->pattern_count; ++k) {
                    tc_walk_pattern(&f->walker, c->patterns[k]);
                    if (c->where_clauses) tc_walk_expr(&f->walker, c->where_clauses[k]);
                }
                walk_body(f, c->stmts, c->stmt_count);
                leave_branch(f, before);
            }
            --b->switches;
            return false;
        case STMT_FOR_IN:
            if (s->as.for_in.is_await && b->async == TC_EFFECT_NO)
                tc_diag_emit(f->ctx, TC_DIAG_ERROR, s->loc, "'async' call in a function that does not support concurrency");
            tc_walk_expr(&f->walker, s->as.for_in.sequence);
            before = f->ended;
            ++b->loops;
            tc_walk_pattern(&f->walker, s->as.for_in.pattern);
            tc_walk_expr(&f->walker, s->as.for_in.where_expr);
            walk_body(f, s->as.for_in.body, s->as.for_in.body_count);
            --b->loops;
            leave_branch(f, before);
            return false;
        case STMT_WHILE:
            ++b->loops;
            walk_conditions(f, s->as.while_stmt.conds, s->as.while_stmt.cond_count);
            walk_body(f, s->as.while_stmt.body, s->as.while_stmt.body_count);
            --b->loops;
            leave_branch(f, before);
            return false;
        case STMT_REPEAT_WHILE:
            ++b->loops;
            walk_body(f, s->as.repeat_while.body, s->as.repeat_while.body_count);
            tc_walk_expr(&f->walker, s->as.repeat_while.cond);
            --b->loops;
            leave_branch(f, before);
            return false;
        default:
            return true;
    }
}

/* Declarations. */

static bool is_type(const AstDecl *d) {
    return d->kind == DECL_STRUCT || d->kind == DECL_CLASS || d->kind == DECL_ENUM || d->kind == DECL_ACTOR ||
           d->kind == DECL_PROTOCOL || d->kind == DECL_EXTENSION;
}

static bool on_value(const Flow *f) {
    return f->types && f->types->type < f->ctx->typedef_count &&
           tc_is_value_type_def(&f->ctx->typedefs[f->types->type]);
}

static TcType *declared_type(Flow *f, const AstType *written) {
    if (!written) return NULL;
    bool silent = f->ctx->silent, failed = f->ctx->spec_had_error;
    f->ctx->silent = true;
    TcType *t = tc_unwrap_alias(f->ctx, tc_resolve(f->ctx, tc_resolve_ast_type(f->ctx, written)));
    f->ctx->silent = silent;
    f->ctx->spec_had_error = failed;
    return t->kind == TC_TY_ERROR ? NULL : t;
}

static void check_thrown_type(Flow *f, const AstType *t) {
    const TcType *type = declared_type(f, t);
    if (!type || type->kind == TC_TY_GEN_PARAM || type->kind == TC_TY_VAR) return;
    if (type->kind == TC_TY_PRIM && type->as.prim == TC_PRIM_NEVER) return;
    if (type->kind == TC_TY_NOMINAL && (type->as.nominal.type_def_idx >= f->ctx->typedef_count ||
                                        !f->ctx->typedefs[type->as.nominal.type_def_idx].ast_decl)) return;
    if (!tc_check_type_conforms(f->ctx, (TcType *)type, sv_from_cstr("Error"), 0))
        tc_diag_emit(f->ctx, TC_DIAG_ERROR, t->loc, "thrown type '%s' does not conform to the 'Error' protocol",
                     tc_ty_str(f->ctx, type));
}

/* The thrown types of the function types in a written type. */
static void check_thrown_types(Flow *f, const AstType *t) {
    while (t && (t->kind == TYPE_ATTRIBUTED || t->kind == TYPE_OPTIONAL))
        t = t->kind == TYPE_ATTRIBUTED ? t->as.attributed.inner : t->as.unary.inner;
    if (!t || t->kind != TYPE_FUNC) return;
    if (t->as.func.throws_type) check_thrown_type(f, t->as.func.throws_type);
    for (uint32_t i = 0; i < t->as.func.param_count; ++i) check_thrown_types(f, t->as.func.params[i]);
    check_thrown_types(f, t->as.func.ret_type);
}

/* The language itself knows these two: going through a sequence throws what its Failure says. */
static bool is_async_sequence(TcContext *ctx, const TcTypeDef *td) {
    static const char *const names[] = {"AsyncSequence", "AsyncIteratorProtocol"};
    for (unsigned k = 0; td->image_id && k < 2; ++k)
        if (td->image_id == sdk_find_nominal(tc_image(ctx), sv_from_cstr("_Concurrency"), sv_from_cstr(names[k]))) return true;
    return false;
}

/* The table of the library does not tell which of its protocols are @rethrows, the image does. */
static bool may_rethrow(const Flow *f, uint32_t tid) {
    TcContext *ctx = f->ctx;
    if (ctx->opts.image) {
        const TcTypeDef *td = &ctx->typedefs[tid];
        if (td->kind != TC_NOM_PROTOCOL) return true;
        const AstDecl *d = td->ast_decl ? td->ast_decl : td->image_id ? sdk_ast(tc_image(ctx), td->image_id) : NULL;
        return !d || is_async_sequence(ctx, td) || has_attribute(&d->attrs, "@rethrows");
    }
    const AstDecl *protocol = ctx->typedefs[tid].ast_decl;
    return !protocol || protocol->kind != DECL_PROTOCOL || ctx->typedefs[tid].inherit_count ||
           has_attribute(&protocol->attrs, "@rethrows");
}

/* A conformance to a @rethrows protocol can throw as well as a function. */
static bool bound_rethrows(const Flow *f, const AstType *t) {
    if (!t) return false;
    if (t->kind == TYPE_COMPOSITION) {
        for (uint32_t i = 0; i < t->as.comp.type_count; ++i)
            if (bound_rethrows(f, t->as.comp.types[i])) return true;
        return false;
    }
    uint32_t tid = t->kind == TYPE_NAMED ? tc_find_typedef_idx(f->ctx, t->as.named.name.name) : TC_NO_INDEX;
    return tid == TC_NO_INDEX || may_rethrow(f, tid);
}

static bool rethrows_by_conformance(const Flow *f, const AstGenericParam *params, uint32_t count) {
    for (uint32_t i = 0; i < count; ++i)
        if (bound_rethrows(f, params[i].constraint)) return true;
    return false;
}

/* `rethrows` needs a parameter that is a throwing function. In a @rethrows protocol it can also be
 * about the requirements of the protocol. Returns true when authorized via a @rethrows conformance. */
static bool check_rethrows(Flow *f, const AstDecl *d) {
    uint32_t type = f->types ? f->types->type : TC_NO_INDEX;
    if (f->types && type >= f->ctx->typedef_count) return false;
    const TcTypeDef *td = f->types ? &f->ctx->typedefs[type] : NULL;
    if (td && td->kind == TC_NOM_PROTOCOL && (!td->ast_decl || has_attribute(&td->ast_decl->attrs, "@rethrows"))) return false;
    for (uint32_t i = 0; i < d->as.func_decl.param_count; ++i) {
        const AstParam *p = &d->as.func_decl.params[i];
        bool generic = false; /* its own, whose names are out of scope here */
        for (uint32_t k = 0; p->type && p->type->kind == TYPE_NAMED && k < d->as.func_decl.generics.param_count; ++k)
            generic |= !p->type->as.named.base && sv_eq(p->type->as.named.name.name, d->as.func_decl.generics.params[k].name.name);
        if (generic) continue;
        if (p->type && p->type->kind == TYPE_OPAQUE && bound_rethrows(f, p->type->as.unary.inner)) return true;
        const TcType *t = declared_type(f, p->type);
        if (t && t->kind == TC_TY_OPTIONAL) t = tc_unwrap_alias(f->ctx, tc_resolve(f->ctx, t->as.inner));
        if (!t || (t->kind == TC_TY_FUNC && t->as.func.is_throws && !p->is_variadic)) return false;
    }
    if (rethrows_by_conformance(f, d->as.func_decl.generics.params, d->as.func_decl.generics.param_count) ||
        d->as.func_decl.where_clause.req_count) return true;
    for (uint32_t at = type; at < f->ctx->typedef_count; at = f->ctx->typedefs[at].parent - 1u) {
        const AstDecl *outer = f->ctx->typedefs[at].ast_decl;
        if (!outer || outer->kind == DECL_TYPEALIAS || outer->as.type_decl.where_clause.req_count ||
            rethrows_by_conformance(f, outer->as.type_decl.generics.params, outer->as.type_decl.generics.param_count)) return true;
    }
    tc_diag_emit(f->ctx, TC_DIAG_ERROR, d->loc, "'rethrows' function must take a throwing function argument");
    return false;
}

/* An initial value or default argument runs on its own, where the variable or function belongs. */
static void check_value(Flow *f, const AstExpr *e, TcEffect allowed, TcIsolation isolation) {
    if (!e) return;
    Body b = {.outer = f->body, .owner = e, .kind = BODY_VALUE, .async = allowed, .throws = allowed,
              .isolation = isolation, .self_rebound = true};
    f->body = &b;
    keep_value(f, e, NULL, true);
    f->body = b.outer;
}

/* The default of an autoclosure may do what the closure may. */
static void check_default(Flow *f, const AstParam *p, TcIsolation isolation) {
    if (!p->default_val || !tc_written_autoclosure(p->type)) {
        check_value(f, p->default_val, TC_EFFECT_NO, isolation);
        return;
    }
    const AstType *t = without_attributes(p->type);
    Body b = {.outer = f->body, .owner = p->default_val, .kind = BODY_VALUE, .async = TC_EFFECT_UNKNOWN, .throws = TC_EFFECT_UNKNOWN,
              .isolation = isolation, .self_rebound = true};
    if (t && t->kind == TYPE_FUNC) {
        b.async = t->as.func.is_async ? TC_EFFECT_YES : TC_EFFECT_NO;
        b.throws = t->as.func.is_throws ? TC_EFFECT_YES : TC_EFFECT_NO;
        b.error = declared_type(f, t->as.func.throws_type);
    }
    f->body = &b;
    keep_value(f, p->default_val, NULL, true);
    f->body = b.outer;
}

static void check_accessors(Flow *f, const AstDecl *d, const AstAccessor *list, uint32_t count) {
    bool is_static = d->mods & (MOD_STATIC | MOD_CLASS);
    bool local = f->body->kind != BODY_TOP && !(f->types && f->types->decl && f->body->outer == NULL);
    for (uint32_t i = 0; i < count; ++i) {
        const AstAccessor *a = &list[i];
        if (a->throws_type) check_thrown_type(f, a->throws_type);
        bool get = sv_eq_cstr(a->kind, "get") || sv_eq_cstr(a->kind, "_read");
        bool changes = get ? (a->mods & MOD_MUTATING) != 0 : !(a->mods & MOD_NONMUTATING);
        Body b = {.outer = f->body, .owner = a, .kind = BODY_FUNC, .async = a->is_async ? TC_EFFECT_YES : TC_EFFECT_NO,
                  .throws = a->is_throws ? TC_EFFECT_YES : TC_EFFECT_NO, .error = declared_type(f, a->throws_type),
                  .self_type = is_static || (local && f->body->self_type)};
        b.isolation = local ? f->body->isolation : tc_declared_isolation(f->ctx, f->map, d);
        if (!is_static && !local && on_value(f)) {
            b.self_inout = changes;
        }
        f->body = &b;
        walk_whole_body(f, a->body, a->body_count, a);
        f->body = b.outer;
    }
}

/* A value that cannot be copied is either lent or given away. */
static void check_parameter_ownership(Flow *f, const AstParam *p) {
    const AstType *t = p->type;
    if (!t || t->kind != TYPE_NAMED || t->as.named.base || t->as.named.generic_arg_count) return;
    TcType *type = declared_type(f, t);
    if (type && is_noncopyable(f, type))
        tc_diag_emit(f->ctx, TC_DIAG_ERROR, t->loc,
                     "parameter of noncopyable type '%s' must specify ownership", tc_ty_str(f->ctx, type));
}

/* A function runs in one place: what says where can only be said once. */
static void check_actor_marks(Flow *f, const AstDecl *d) {
    const AstParam *first = NULL;
    for (uint32_t i = 0; i < d->as.func_decl.param_count; ++i) {
        const AstParam *p = &d->as.func_decl.params[i];
        if (!is_isolated(p)) continue;
        SrcLoc loc = p->name.loc.line ? p->name.loc : d->loc;
        if (first && judges_races(f)) tc_diag_emit(f->ctx, TC_DIAG_ERROR, loc, "cannot have more than one 'isolated' parameter");
        first = p;
        const TcType *t = declared_type(f, p->type);
        if (t && t->kind == TC_TY_OPTIONAL) t = tc_unwrap_alias(f->ctx, tc_resolve(f->ctx, t->as.inner));
        uint32_t tid = t && t->kind == TC_TY_NOMINAL ? t->as.nominal.type_def_idx : TC_NO_INDEX;
        bool other = t && (t->kind == TC_TY_PRIM || t->kind == TC_TY_ARRAY || t->kind == TC_TY_TUPLE);
        if (tid < f->ctx->typedef_count && f->ctx->typedefs[tid].ast_decl)
            other = f->ctx->typedefs[tid].ast_decl->kind == DECL_STRUCT || f->ctx->typedefs[tid].ast_decl->kind == DECL_ENUM ||
                    f->ctx->typedefs[tid].ast_decl->kind == DECL_CLASS;
        if (other)
            tc_diag_emit(f->ctx, TC_DIAG_ERROR, loc, "'isolated' parameter type '%s' does not conform to 'Actor'",
                         tc_ty_str(f->ctx, t));
    }
    bool concurrent = has_attribute(&d->attrs, "@concurrent"), global = false;
    for (uint32_t i = 0; i < d->attrs.count; ++i) {
        AstAttrList one = {.items = &d->attrs.items[i], .count = 1};
        TcIsolation written;
        global |= tc_written_isolation(f->ctx, &one, 0, &written) && written.kind == TC_ISOLATION_GLOBAL_ACTOR;
    }
    if (concurrent && !(d->mods & MOD_ASYNC))
        tc_diag_emit(f->ctx, TC_DIAG_ERROR, d->loc, "cannot use @concurrent on a function that is not async");
    if (global && (concurrent || (first && judges_races(f))))
        tc_diag_emit(f->ctx, TC_DIAG_ERROR, d->loc, "function with a global actor cannot have %s",
                     concurrent ? "'@concurrent'" : "an 'isolated' parameter");
}

static void check_function(Flow *f, const AstDecl *d) {
    uint32_t owner, file;
    bool local = !tc_declared_in(f->map, d, &owner, &file);
    bool synthesized_init = !local && d->kind == DECL_INIT && !d->text.len && f->types && f->types->decl;
    TcIsolation isolation = local ? (TcIsolation){.kind = TC_ISOLATION_UNKNOWN}
                          : synthesized_init ? tc_declared_isolation(f->ctx, f->map, f->types->decl)
                          : tc_declared_isolation(f->ctx, f->map, d);
    for (uint32_t i = 0; i < d->as.func_decl.param_count; ++i) {
        /* Default arguments ran on no actor before language mode 6, except stored-property defaults
         * cloned into a synthesized memberwise initializer. */
        TcIsolation around = races_are_errors(f) || synthesized_init ? isolation : (TcIsolation){.kind = TC_ISOLATION_NONE};
        check_default(f, &d->as.func_decl.params[i], around);
        check_thrown_types(f, d->as.func_decl.params[i].type);
        if (d->kind != DECL_SUBSCRIPT) check_parameter_ownership(f, &d->as.func_decl.params[i]);
    }
    if (d->kind == DECL_SUBSCRIPT) {
        check_accessors(f, d, d->as.func_decl.accessors, d->as.func_decl.accessor_count);
        return;
    }
    bool is_static = d->mods & (MOD_STATIC | MOD_CLASS), init = d->kind == DECL_INIT;
    Body b = {.outer = f->body, .owner = d, .kind = BODY_FUNC,
              .async = d->mods & MOD_ASYNC ? TC_EFFECT_YES : TC_EFFECT_NO,
              .throws = d->mods & (MOD_THROWS | MOD_RETHROWS) ? TC_EFFECT_YES : TC_EFFECT_NO,
              .error = declared_type(f, d->as.func_decl.throws_type), .runs_async = (d->mods & MOD_ASYNC) != 0,
              .rethrows = (d->mods & MOD_RETHROWS) != 0};
    check_actor_marks(f, d);
    if (d->as.func_decl.throws_type) check_thrown_type(f, d->as.func_decl.throws_type);
    if (b.rethrows) b.rethrows_conformance = check_rethrows(f, d);
    /* A generic parameter of the function can be any error, unless a constraint says which. */
    const AstType *thrown = d->as.func_decl.throws_type;
    if (thrown && thrown->kind == TYPE_NAMED && !thrown->as.named.base) {
        bool own = false;
        for (uint32_t i = 0; i < d->as.func_decl.generics.param_count; ++i)
            own |= sv_eq(d->as.func_decl.generics.params[i].name.name, thrown->as.named.name.name);
        if (own) b.error = d->as.func_decl.where_clause.req_count ? NULL
                                                                  : tc_mk_gen(f->ctx, thrown->as.named.name.name, 0);
    }
    if (local) {
        bool sendable = false;
        for (uint32_t i = 0; i < d->attrs.count; ++i)
            if (sv_eq_cstr(d->attrs.items[i].name, "@Sendable")) sendable = true;
        if (!tc_written_isolation(f->ctx, &d->attrs, d->mods, &b.isolation) && !sendable)
            b.isolation = f->body->isolation;
        if (sendable && b.isolation.kind == TC_ISOLATION_UNKNOWN) b.isolation.kind = TC_ISOLATION_NONE;
        if (tc_isolated_parameter(d)) b.isolation = (TcIsolation){.kind = TC_ISOLATION_UNKNOWN};
        tc_add_isolation(f->ctx, f->map, d, b.isolation);
        b.self_free = f->body->self_free;
        b.self_rebound = f->body->self_rebound;
        b.self_type = f->body->self_type;
    } else {
        b.isolation = isolation;
        b.self_free = init || d->kind == DECL_DEINIT;
        b.self_type = is_static;
        if (!is_static && on_value(f)) {
            b.self_inout = init || (d->mods & MOD_MUTATING);
        }
    }
    Ended *before = f->ended;
    f->body = &b;
    walk_whole_body(f, d->as.func_decl.body, d->as.func_decl.body_count, d);
    f->body = b.outer;
    f->ended = before;
}

/* Whether the type conforms to a protocol that the sources do not declare. */
static bool has_library_protocol(const Flow *f, uint32_t type) {
    if (type >= f->ctx->typedef_count) return true;
    const TcTypeDef *td = &f->ctx->typedefs[type];
    for (uint32_t i = 0; i < td->inherit_count; ++i) {
        uint32_t t = tc_find_typedef_idx(f->ctx, td->inherits[i]);
        if (t == TC_NO_INDEX || !f->ctx->typedefs[t].ast_decl) return true;
    }
    return false;
}

/* A stored static variable is shared by everything that runs. One that
 * may satisfy a requirement of a library is left alone: modules written
 * for the older language mode declare those as variables. */
static void check_shared_state(Flow *f, const AstDecl *d) {
    if (!judges_races(f) || d->kind != DECL_VAR || !(d->mods & (MOD_STATIC | MOD_CLASS)) || (d->mods & MOD_NONISOLATED) ||
        d->attrs.count || !tc_is_stored(d) || !d->as.var_decl.binding_count ||
        d->as.var_decl.bindings[0].has_accessor_block || !f->types || has_library_protocol(f, f->types->type) ||
        tc_declared_isolation(f->ctx, f->map, d).kind != TC_ISOLATION_NONE) return;
    const AstPattern *p = d->as.var_decl.bindings[0].pattern;
    if (!p || p->kind != PAT_IDENT) return;
    tc_diag_emit(f->ctx, TC_DIAG_ERROR, p->loc.line ? p->loc : d->loc,
                 "static property '%.*s' is not concurrency-safe because it is nonisolated global shared mutable state",
                 (int)p->as.ident.name.len, p->as.ident.name.ptr);
}

/* The initial value of such a variable is an argument: `@W var x = v` calls W(wrappedValue: v). */
static bool is_wrapped(TcContext *ctx, const AstDecl *d) {
    uint32_t wrapper;
    for (uint32_t i = 0; i < d->attrs.count; ++i) if (tc_attribute_is_wrapper(ctx, &d->attrs.items[i], &wrapper)) return true;
    return false;
}

static bool enter_decl(void *data, const AstDecl *d) {
    Flow *f = data;
    if (is_type(d)) {
        Lexical t = {f->types, d, TC_NO_INDEX, f->file};
        uint32_t file;
        if (!tc_declared_in(f->map, d, &t.type, &file)) t.type = TC_NO_INDEX;
        if (d->kind == DECL_EXTENSION) {
            const AstType *x = d->as.type_decl.ext_type;
            t.type = x && x->kind == TYPE_NAMED ? tc_find_typedef_idx(f->ctx, x->as.named.name.name) : TC_NO_INDEX;
        }
        if (judges_races(f) && d->kind != DECL_EXTENSION && d->kind != DECL_PROTOCOL)
            tc_check_sendable_type(f->ctx, f->map, d, t.type);
        Body *around = f->body, top = {.kind = BODY_TOP, .async = TC_EFFECT_UNKNOWN, .throws = TC_EFFECT_UNKNOWN};
        if (around->kind != BODY_TOP) tc_note_local_type(f->map, d, &around->isolation);
        Ended *before = f->ended;
        f->types = &t;
        f->body = &top;
        for (uint32_t i = 0; i < d->as.type_decl.member_count; ++i) tc_walk_decl(&f->walker, d->as.type_decl.members[i]);
        f->body = around;
        f->types = t.outer;
        f->ended = before;
        return false;
    }
    switch (d->kind) {
        case DECL_FUNC: case DECL_INIT: case DECL_DEINIT: case DECL_SUBSCRIPT:
            check_function(f, d);
            return false;
        case DECL_VAR: case DECL_LET: {
            bool member = f->types && f->body->kind == BODY_TOP && !f->body->outer;
            bool global = !f->types && f->body->kind == BODY_TOP && !tc_may_be_script(f->map);
            for (uint32_t i = 0; i < d->as.var_decl.binding_count; ++i) {
                const AstPatternBinding *b = &d->as.var_decl.bindings[i];
                check_thrown_types(f, b->type);
                if (b->init && plain(b->init)->kind == EXPR_CLOSURE && is_wrapped(f->ctx, d)) f->given = plain(b->init);
                if (member) {
                    check_value(f, b->init, TC_EFFECT_NO, tc_declared_isolation(f->ctx, f->map, d));
                } else if (global) {
                    check_value(f, b->init, TC_EFFECT_UNKNOWN, tc_declared_isolation(f->ctx, f->map, d));
                } else if (b->init && (d->mods & MOD_ASYNC)) {
                    /* It starts a child task, so marks are not needed here. */
                    if (f->body->async == TC_EFFECT_NO)
                        tc_diag_emit(f->ctx, TC_DIAG_ERROR, d->loc, "'async let' in a function that does not support concurrency");
                    Body child = {.outer = f->body, .owner = b, .kind = BODY_CLOSURE, .async = TC_EFFECT_YES,
                                  .throws = TC_EFFECT_YES, .tries = 1, .awaits = 1};
                    child.isolation.kind = TC_ISOLATION_UNKNOWN;
                    f->body = &child;
                    tc_walk_expr(&f->walker, b->init);
                    f->body = child.outer;
                } else {
                    bool wildcard = b->pattern && b->pattern->kind == PAT_WILDCARD;
                    if (wildcard) tc_walk_expr(&f->walker, b->init);
                    else keep_value(f, b->init, "binding", d->kind != DECL_LET);
                    if (b->init && b->type) check_lost_actor(f, b->init, declared_type(f, b->type));
                }
                check_accessors(f, d, b->accessors, b->accessor_count);
            }
            if (member) check_shared_state(f, d);
            return false;
        }
        case DECL_ENUM_CASE: case DECL_POUND_EXPR:
            return false;
        default:
            return true;
    }
}

void tc_check_flow(TcContext *ctx, const SourceFile *const *files, size_t count) {
    if (!count || ctx->silent) return;
    Flow f = {.ctx = ctx, .map = tc_isolation_map(ctx, files, count)};
    f.walker = (TcWalker){.data = &f, .made = ctx, .enter_expr = enter_expr, .leave_expr = leave_expr,
                          .enter_stmt = enter_stmt, .enter_decl = enter_decl};
    TcEffect allowed = tc_is_script(f.map) ? TC_EFFECT_YES : TC_EFFECT_UNKNOWN;
    for (size_t i = 0; i < count; ++i) {
        if (!files[i]) continue;
        Body top = {.kind = BODY_TOP, .async = allowed, .throws = allowed};
        if (tc_script_is_on_main(f.map)) top.isolation = (TcIsolation){.kind = TC_ISOLATION_GLOBAL_ACTOR, .actor = tc_main_actor(ctx)};
        else if (tc_is_script(f.map)) top.isolation.kind = TC_ISOLATION_NONE;
        f.body = &top;
        f.file = ctx->cur_file = (uint32_t)i;
        f.ended = NULL;
        for (uint32_t k = 0; k < files[i]->decl_count; ++k) tc_walk_decl(&f.walker, files[i]->decls[k]);
    }
}

void tc_check_flow_file(TcContext *ctx, uint32_t file_idx) {
    if (!ctx->own_files || file_idx >= ctx->own_file_count || !ctx->own_files[file_idx] || ctx->silent) return;
    if (!ctx->flow_iso_map) {
        ctx->flow_iso_map = tc_isolation_map(ctx, ctx->own_files, ctx->own_file_count);
        ctx->flow_iso_tds = ctx->typedef_count;
    } else if (ctx->flow_iso_tds < ctx->typedef_count) {
        tc_isolation_map_add_typedefs(ctx, ctx->flow_iso_map, ctx->flow_iso_tds);
        ctx->flow_iso_tds = ctx->typedef_count;
    }
    Flow f = {.ctx = ctx, .map = ctx->flow_iso_map};
    f.walker = (TcWalker){.data = &f, .made = ctx, .enter_expr = enter_expr, .leave_expr = leave_expr,
                          .enter_stmt = enter_stmt, .enter_decl = enter_decl};
    TcEffect allowed = tc_is_script(f.map) ? TC_EFFECT_YES : TC_EFFECT_UNKNOWN;
    Body top = {.kind = BODY_TOP, .async = allowed, .throws = allowed};
    if (tc_script_is_on_main(f.map)) top.isolation = (TcIsolation){.kind = TC_ISOLATION_GLOBAL_ACTOR, .actor = tc_main_actor(ctx)};
    else if (tc_is_script(f.map)) top.isolation.kind = TC_ISOLATION_NONE;
    f.body = &top;
    f.file = ctx->cur_file = file_idx;
    f.ended = NULL;
    const SourceFile *sf = ctx->own_files[file_idx];
    for (uint32_t k = 0; k < sf->decl_count; ++k) tc_walk_decl(&f.walker, sf->decls[k]);
}
