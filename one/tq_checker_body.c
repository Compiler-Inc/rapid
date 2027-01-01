/*
 * tq_checker_body.c: variables, closures, bodies, patterns, loops, errors, isolation, key paths.
 *
 * Measured with the stock compiler: a closure takes parameters, result, `async`, `@Sendable`, the global actor and
 * escaping from the function type its place wants, and never `throws`: that it has only if it throws itself, and then
 * always `any Error` unless a type is written. A `throw` counts as `any Error` for the `do` around it; a call with a
 * typed error counts as that type.
 */
#include "tq_checker.h"
#include "tb.h"
#include "dcl_image.h"
#include "dcl_sendable.h"
#include "desugar.h"


static const Ty *any_error(TqFile *f) {
    const Dcl *error = dcl_known(f->cx, DCL_K_ERROR);
    return error ? ty_exist(f->cx, &error, 1, NULL, false, NULL, 0) : TQ_UNKNOWN(f, "Error is missing");
}

static const Ty *known_or(TqFile *f, const Ty *t, const char *why) { return ty_known(t) ? t : TQ_UNKNOWN(f, why); }

/* ---- Variables ---- */

/* The binding that declares the name `sub`, and the number of the name in its pattern. */
static bool binding_of_sub(const AstDecl *var, uint32_t *sub, uint32_t *index) {
    for (*index = 0; *index < var->as.var_decl.binding_count; ++*index) {
        uint32_t names = tq_pattern_names(var->as.var_decl.bindings[*index].pattern);
        if (*sub < names) return true;
        *sub -= names;
    }
    return false;
}

/* The part of `t` that the name `*sub` of the pattern takes. */
static const Ty *part_of(TqFile *f, const AstPattern *p, const Ty *t, uint32_t *sub) {
    if (!t) return NULL;
    if (p->kind == PAT_VALUE_BINDING) return part_of(f, p->as.binding.inner, t, sub);
    if (p->kind == PAT_IDENT) return t;
    if (p->kind != PAT_TUPLE) return TQ_UNKNOWN(f, "a pattern that takes no value apart");
    if (p->as.tuple.elem_count == 1 && t->kind != TY_TUPLE) return part_of(f, p->as.tuple.elems[0].pat, t, sub);
    if (t->kind != TY_TUPLE || t->as.tuple.count != p->as.tuple.elem_count)
        return TQ_UNKNOWN(f, "a tuple pattern for something else");
    for (uint32_t i = 0; i < p->as.tuple.elem_count; ++i) {
        uint32_t names = tq_pattern_names(p->as.tuple.elems[i].pat);
        if (*sub < names) return part_of(f, p->as.tuple.elems[i].pat, t->as.tuple.elems[i].type, sub);
        *sub -= names;
    }
    return NULL;
}

static bool mentions_any(const Ty *t) {
    if (!(t->flags & TY_HAS_EXIST)) return false;
    if (t->kind == TY_EXIST) return !t->as.exist.proto_count && !t->as.exist.superclass && !t->as.exist.inverses;
    if (t->kind == TY_NOMINAL)
        for (uint32_t i = 0; i < t->as.nominal.arg_count; ++i)
            if (mentions_any(t->as.nominal.args[i])) return true;
    if (t->kind == TY_TUPLE)
        for (uint32_t i = 0; i < t->as.tuple.count; ++i)
            if (mentions_any(t->as.tuple.elems[i].type)) return true;
    return false;
}

/* What the checker found for a value that has no answer here. It puts `Any` for what it could not work out. The reason
 * why the value has none says more than that of the type. */
static const Ty *found_type(TqFile *f, const TcType *found, const TqPlace *place) {
    const char *why = f->why;
    const Ty *t = tq_type_of(f, found, place);
    if (t && !mentions_any(t)) return t;
    return TQ_UNKNOWN(f, why ? why : t ? "the checker found Any" : f->why);
}

bool tq_type_has_some(const AstType *t) {
    if (!t) return false;
    switch (t->kind) {
        case TYPE_OPAQUE: return true;
        case TYPE_OPTIONAL: case TYPE_IUO: case TYPE_ARRAY: case TYPE_PACK_EXPANSION: case TYPE_PACK_ELEMENT:
        case TYPE_EXISTENTIAL:
            return tq_type_has_some(t->as.unary.inner);
        case TYPE_ATTRIBUTED:
            return tq_type_has_some(t->as.attributed.inner);
        case TYPE_DICT:
            return tq_type_has_some(t->as.dict.key) || tq_type_has_some(t->as.dict.value);
        case TYPE_TUPLE:
            for (uint32_t i = 0; i < t->as.tuple.elem_count; ++i)
                if (tq_type_has_some(t->as.tuple.elems[i].type)) return true;
            return false;
        case TYPE_NAMED:
            for (uint32_t i = 0; i < t->as.named.generic_arg_count; ++i)
                if (tq_type_has_some(t->as.named.generic_args[i])) return true;
            return false;
        case TYPE_FUNC:
            for (uint32_t i = 0; i < t->as.func.param_count; ++i)
                if (tq_type_has_some(t->as.func.params[i])) return true;
            return tq_type_has_some(t->as.func.ret_type);
        default: return false;
    }
}

const Ty *tq_binding_type(TqFile *f, const AstDecl *var, uint32_t index, const TqPlace *place) {
    if (index >= var->as.var_decl.binding_count) return TQ_UNKNOWN(f, "no such binding");
    const AstPatternBinding *b = &var->as.var_decl.bindings[index];
    const AstExpr *value = b->typed_by_getter ? ast_lazy_value(b) : b->init ? b->init : tc_getter_value(b);
    const Dcl *owner = place ? tq_place_owner(f, place) : NULL;
    const bool local_some = value && b->type && (!owner || owner->kind != DCL_VAR) && tq_type_has_some(b->type);
    if (b->type && !local_some) {
        bool left_out = false;
        const Ty *t = tq_resolve_open(f, b->type, place, value ? &left_out : NULL);
        if (!left_out) return t;
    }
    if (b->storage_of) {
        const Dcl *lazy = tq_map_get(&f->locals, b->storage_of) ? NULL : dcl_of_ast(f->cx, b->storage_of, 0);
        const Ty *t = lazy ? dcl_type(f->cx, lazy) : tq_name_type(f, b->storage_of, 0, place);
        return ty_known(t) ? ty_optional(f->cx, t) : lazy ? tq_unknown_dcl(f, lazy, "the type of a lazy variable is not known") : NULL;
    }
    const TcType *found = tc_binding_type(f->mod->tc, var, index);
    TqNode *init = value ? tq_node(f, value) : NULL;
    if (init && !place) place = init->place;
    const Ty *t = init ? tq_expr_type(f, init) : NULL;
    if (!t) return found_type(f, found, place);
    if ((var->mods & MOD_WEAK) && !ty_wrapped(f->cx, t)) t = ty_optional(f->cx, t);
    if (local_some || tq_agrees(f, t, found)) return t;
    /* `let s: Set? = [1]`: the value becomes an Optional first. */
    return b->type ? found_type(f, found, place) : TQ_UNKNOWN(f, "the checker found another type for a variable");
}

const Ty *tq_name_type(TqFile *f, const AstDecl *var, uint32_t sub, const TqPlace *place) {
    uint32_t index = 0;
    if ((var->kind != DECL_VAR && var->kind != DECL_LET) || !binding_of_sub(var, &sub, &index))
        return TQ_UNKNOWN(f, "no such variable");
    const Ty *t = part_of(f, var->as.var_decl.bindings[index].pattern, tq_binding_type(f, var, index, place), &sub);
    f->cx->infer_why = ty_known(t) ? NULL : f->why;
    return t;
}

/* A local binding of the form `let x: some P = value` has no opaque
 * descriptor. Substitutions using x must agree with its storage type. */
const Ty *tq_local_opaque(TqFile *f, const TqOpaque *o) {
    const AstDecl *var = o->decl;
    if (o->index || (var->kind != DECL_VAR && var->kind != DECL_LET)) return NULL;
    const TqPlace *place = tq_map_get(&f->locals, var);
    uint32_t sub = o->sub, index;
    if (!place || !binding_of_sub(var, &sub, &index)) return NULL;
    const AstPatternBinding *b = &var->as.var_decl.bindings[index];
    if (!b->init || !b->type || b->type->kind != TYPE_OPAQUE) return NULL;
    return tq_binding_type(f, var, index, place);
}

static const DclParam *param_of(TqFile *f, const TqVar *v) {
    const Dcl *func = tq_source_decl(f, v->decl, sv_empty());
    const DclParam *params = NULL;
    uint32_t count = 0;
    if (!func) return NULL;
    if (!dcl_params(f->cx, func, &params, &count) || v->sub >= count)
        return tq_unknown_dcl(f, func, "the parameters of a declaration are not known");
    return &params[v->sub];
}

bool tq_param_is_mutable(TqFile *f, const TqVar *v, bool *out) {
    TyOwn own = TY_OWN_DEFAULT;
    if (v->kind == TQ_VAR_CLOSURE_PARAM) {
        const TqShape *s = tq_shape(f, tq_node(f, v->closure));
        if (!s || v->sub >= s->func.param_count) return TQ_NO(f, "the type of a closure is not known");
        own = s->func.params[v->sub].own;
    } else {
        const DclParam *p = param_of(f, v);
        if (!p) return false;
        own = p->own == TY_OWN_CONSUMING && !(p->decl && !(p->decl->flags & DCL_F_LET)) ? TY_OWN_DEFAULT : p->own;
    }
    *out = own == TY_OWN_INOUT || own == TY_OWN_CONSUMING;
    return true;
}

static const Ty *array_of(TqFile *f, const Ty *t) {
    const Dcl *array = dcl_known(f->cx, DCL_K_ARRAY);
    return array ? ty_nominal(f->cx, array, &t, 1) : TQ_UNKNOWN(f, "Array is missing");
}

static const Ty *implicit_type(TqFile *f, const TqVar *v) {
    if (v->caught) {
        bool known = false;
        const Ty *t = tq_thrown_by_stmt(f, v->caught, &known);
        return t || !known ? t : any_error(f);
    }
    const Dcl *storage = tq_place_owner(f, v->place);
    if (storage && storage->kind == DCL_ACCESSOR) storage = storage->parent;
    const Ty *t = storage ? dcl_type(f->cx, storage) : NULL;
    if (t && storage->kind == DCL_SUBSCRIPT && t->kind == TY_FUNC) t = t->as.func.result;
    return known_or(f, t, "the type of a variable is not known");
}

static const Ty *capture_type(TqFile *f, const TqVar *v) {
    TqNode *init = v->capture->init ? tq_node(f, v->capture->init) : NULL;
    const Ty *t = init ? tq_expr_type(f, init) : v->outer ? tq_var_type(f, v->outer) : NULL;
    if (!t && !init && sv_eq_cstr(v->name, "self")) t = tq_place_self(f, v->place->outer);
    if (!t) return TQ_UNKNOWN(f, "the type of a captured value is not known");
    return (v->capture->mods & MOD_WEAK) && !ty_wrapped(f->cx, t) ? ty_optional(f->cx, t) : t;
}

static const Ty *pattern_var_type(TqFile *f, const TqVar *v) {
    if (v->written) return tq_type_of(f, tc_expr_type(f->mod->tc, v->written), v->place);
    const TcType *found = tc_pattern_type(f->mod->tc, v->pattern);
    if (!v->unwraps && !v->outer) {
        const Ty *whole = tq_type_of(f, found, v->place);
        const TqLoopRec *rec = whole || !v->loop || !tq_has_function(f, found) ? NULL : tq_map_get(&f->by_loop, v->loop);
        const TqForIn *loop = rec ? tq_loop(f, rec) : NULL;
        if (!loop) return whole;
        uint32_t number = v->sub;                      /* a function has all its words only in the list */
        whole = part_of(f, v->loop->as.for_in.pattern, loop->element_type, &number);
        return whole && tq_agrees(f, whole, found) ? whole : TQ_UNKNOWN(f, "the checker found another type for a variable");
    }
    const Ty *t = v->unwraps ? tq_expr_type(f, tq_node(f, v->unwraps)) : tq_var_type(f, v->outer);
    if (!t) return found_type(f, found, v->place);
    t = ty_wrapped(f->cx, t);
    if (t && v->whole) {
        uint32_t number = v->sub;
        if (!(t = part_of(f, v->whole, t, &number))) return NULL;
    }
    return t && tq_agrees(f, t, found) ? t : TQ_UNKNOWN(f, "the checker found another type for a variable");
}

static const Ty *find_var_type(TqFile *f, TqVar *v) {
    switch (v->kind) {
        case TQ_VAR_BINDING: return tq_name_type(f, v->decl, v->sub, v->place);
        case TQ_VAR_PARAM: {
            const DclParam *p = param_of(f, v);
            if (!p) return NULL;
            if (!ty_known(p->type)) return TQ_UNKNOWN(f, "the type of a parameter is not known");
            return p->variadic ? array_of(f, p->type) : p->type;
        }
        case TQ_VAR_CLOSURE_PARAM: {
            const TqShape *s = tq_shape(f, tq_node(f, v->closure));
            return s && v->sub < s->func.param_count
                       ? (s->func.params[v->sub].variadic ? array_of(f, s->func.params[v->sub].type) : s->func.params[v->sub].type)
                       : TQ_UNKNOWN(f, "the type of a closure is not known");
        }
        case TQ_VAR_CAPTURE: return capture_type(f, v);
        case TQ_VAR_PATTERN: return pattern_var_type(f, v);
        case TQ_VAR_IMPLICIT: return implicit_type(f, v);
        case TQ_VAR_MATCHED: return tq_type_of(f, tc_expr_type(f->mod->tc, v->written), v->place);
    }
    return NULL;
}

const Ty *tq_var_type(TqFile *f, TqVar *v) {
    if (v->state == TQ_BUSY) return TQ_UNKNOWN(f, "a variable whose type depends on itself");
    if (v->state == TQ_UNASKED) {
        const char *before = tq_open_question(f);
        v->state = TQ_BUSY;
        v->type = find_var_type(f, v);
        v->state = TQ_DONE;
        tq_close_question(f, before, v->type != NULL);
        v->why = f->why;
    }
    return v->type ? v->type : TQ_UNKNOWN(f, v->why);
}

/* `borrowing` is written at the parameter of a closure itself, it does not only come from the type it has to have. */
static bool is_written_lent(const TqVar *v) {
    const AstExpr *e = v->kind == TQ_VAR_CLOSURE_PARAM ? v->closure : NULL;
    const AstType *t = e && v->sub < e->as.closure.param_count ? e->as.closure.params[v->sub].type : NULL;
    for (; t && t->kind == TYPE_ATTRIBUTED; t = t->as.attributed.inner)
        if (ast_has_specifier(t, "borrowing")) return true;
    return false;
}

static const Dcl *fact(TqFile *f, const TqVar *v, const Ty *type, const Dcl *owner) {
    Dcl like = {.kind = v->kind == TQ_VAR_CLOSURE_PARAM ? DCL_PARAM : DCL_VAR, .flags = (v->is_let ? DCL_F_LET : 0u) | (is_written_lent(v) ? DCL_F_BORROWING : 0u),
                .access = DCL_INTERNAL, .name = v->name, .parent = owner, .sub = v->sub, .file = f->cx->file,
                .loc = v->loc};
    TyRefKind ref = TY_REF_WEAK;
    bool is_ref = v->capture && (v->capture->mods & (MOD_WEAK | MOD_UNOWNED | MOD_UNOWNED_SAFE | MOD_UNOWNED_UNSAFE));
    if (is_ref && !(v->capture->mods & MOD_WEAK))
        ref = v->capture->mods & MOD_UNOWNED_UNSAFE ? TY_REF_UNMANAGED : TY_REF_UNOWNED;
    return dcl_add_fact(f->cx, &like, type, NULL, NULL, 0, is_ref ? &ref : NULL, (DclIso){0});
}

/* The value of a setter or observer, and the parameters of a subscript, which each accessor has as its own. */
static const Dcl *accessor_param(TqFile *f, const TqVar *v, const Dcl *accessor) {
    const DclParam *params = NULL;
    uint32_t count = 0;
    if (dcl_params(f->cx, accessor, &params, &count))
        for (uint32_t i = 0; i < count; ++i)
            if (sv_eq(params[i].name, v->name) && params[i].decl) return params[i].decl;
    return TQ_UNKNOWN(f, "a parameter of an accessor is not known");
}

static const Dcl *find_var_dcl(TqFile *f, TqVar *v) {
    const Dcl *owner = tq_place_owner(f, v->place);
    if (!owner) return NULL;
    if (v->kind == TQ_VAR_BINDING) {
        const Dcl *known = dcl_of_ast(f->cx, v->decl, v->sub);
        if (known && !dcl_is_in_code(known)) return known;
        const Dcl *d = dcl_add_local(f->cx, v->decl, v->sub, owner);
        const Ty *type = d ? tq_var_type(f, v) : NULL;
        if (type) dcl_give_local_type(f->cx, d, type);
        return d;
    }
    if (v->kind == TQ_VAR_PARAM) {
        if (owner->kind == DCL_ACCESSOR) return accessor_param(f, v, owner);
        const DclParam *p = param_of(f, v);
        return !p || p->decl ? (p ? p->decl : NULL) : TQ_UNKNOWN(f, "a parameter without a declaration");
    }
    if (v->kind == TQ_VAR_IMPLICIT && !v->caught) return accessor_param(f, v, owner);
    const Ty *type = tq_var_type(f, v);
    return type ? fact(f, v, type, owner) : NULL;
}

const Dcl *tq_var_dcl(TqFile *f, TqVar *v) {
    if (v->dcl_state == TQ_BUSY) return TQ_UNKNOWN(f, "a variable that depends on itself");
    if (v->dcl_state == TQ_UNASKED) {
        const char *before = tq_open_question(f);
        v->dcl_state = TQ_BUSY;
        v->dcl = find_var_dcl(f, v);
        v->dcl_state = TQ_DONE;
        tq_close_question(f, before, v->dcl != NULL);
        v->dcl_why = f->why;
    }
    return v->dcl ? v->dcl : TQ_UNKNOWN(f, v->dcl_why);
}

/* ---- Errors ---- */

static bool getter_throws(TqFile *f, const Dcl *storage, const Ty **out) {
    const Dcl *get = storage ? dcl_accessor(f->cx, storage, DCL_GET) : NULL;
    const Ty *t = get ? dcl_type(f->cx, get) : NULL;
    *out = t && t->kind == TY_FUNC ? t->as.func.thrown : NULL;
    return *out || TQ_NO(f, "the error of a getter is not known");
}

static bool var_throws(TqFile *f, TqVar *v, const Ty **out) {
    if (v->kind != TQ_VAR_BINDING) return true;
    if (!(v->decl->mods & MOD_ASYNC)) {
        if (!v->binding->accessor_count) return true;
        const Dcl *d = tq_var_dcl(f, v), *get = d ? dcl_accessor(f->cx, d, DCL_GET) : NULL;
        if (!d) return false;
        return !get || !(get->flags & DCL_F_THROWS) || getter_throws(f, d, out);
    }
    bool known = false;
    *out = tq_thrown_by_binding(f, v->decl, v->binding_index, &known);
    return known;
}

/* The getter of a subscript, whose type does not say that it waits or throws. A value, a cast and a builtin of a
 * library body are called without a declaration. */
static const Dcl *subscript_getter(TqFile *f, const TqCall *c) {
    const bool is_one = c->kind != TQ_CALL_VALUE && c->kind != TQ_CALL_CAST && c->callee.decl &&
                        c->callee.decl->kind == DCL_SUBSCRIPT;
    return is_one ? dcl_accessor(f->cx, c->callee.decl, DCL_GET) : NULL;
}

/* What one use under a `try` throws. */
static bool site_throws(TqFile *f, TqNode *n, const Ty **out) {
    *out = NULL;
    if (n->expr->kind == EXPR_CALL || n->expr->kind == EXPR_SUBSCRIPT || n->expr->kind == EXPR_BINARY ||
        n->expr->kind == EXPR_PREFIX || n->expr->kind == EXPR_POSTFIX || n->expr->kind == EXPR_ASSIGN) {
        if (n->expr->kind == EXPR_ASSIGN && sv_eq_cstr(n->expr->as.op_expr.op, "=")) return true;
        const TqCall *c = tq_expr_call(f, n);
        if (!c) return tq_is_literal(n->expr);
        const Dcl *get = subscript_getter(f, c);
        if (get && get->flags & DCL_F_THROWS) return getter_throws(f, c->callee.decl, out);
        if (!c->can_throw || c->kind == TQ_CALL_CAST) return true;
        *out = c->func_type ? c->func_type->as.func.thrown : NULL;
        return *out || TQ_NO(f, "the error of a call is not known");
    }
    if (n->var) return var_throws(f, n->var, out);
    if (n->parent && n->role == TQ_ROLE_PLAIN && n->parent->expr->kind == EXPR_CALL) return true;
    const TcDeclRef *d = tc_expr_decl(f->mod->tc, n->expr);
    if (!d) return TQ_NO(f, "the checker names no declaration");
    if ((d->kind != TC_REF_PROPERTY && d->kind != TC_REF_VAR) || (!d->is_throws && !d->declaration)) return true;
    const TqRef *r = tq_expr_ref(f, n);
    if (r && !d->is_throws) return true;
    return getter_throws(f, r ? r->decl : NULL, out);
}

bool tq_throws_inside(TqFile *f, const AstExpr *e, bool *out) {
    const TqNode *whole = tq_node(f, e);
    *out = false;
    if (!whole) return TQ_NO(f, "an expression outside of every body");
    for (uint32_t i = whole->number; i < whole->end && !*out; ++i) {
        TqNode *n = f->nodes.items[i];
        const Ty *thrown = NULL;
        /* Under a `try?` around the whole one inside cannot be told: then an error is taken as possible. */
        const bool kept = n->guarded_try && !whole->guarded_try;
        if (n->place->body != whole->place->body || kept || !tq_may_throw(n->expr)) continue;
        if (!site_throws(f, n, &thrown)) return false;
        *out = thrown != NULL;
    }
    return true;
}

/* `catch let e as NSError`, `as Error` or `as Any` without `where` takes every error, `as Problem` only some. TY_CANNOT_TELL:
 * a superclass of NSError, where stock answers in more than one way. */
static TyAnswer cast_takes_all(TqFile *f, const AstStmt *s) {
    TyAnswer all = TY_NO;
    for (uint32_t i = 0; i < s->as.do_stmt.catch_count; ++i) {
        const AstCatchClause *c = &s->as.do_stmt.catches[i];
        for (uint32_t k = 0; k < c->pattern_count; ++k) {
            const AstPattern *p = c->patterns[k];
            while (p && p->kind == PAT_VALUE_BINDING) p = p->as.binding.inner;
            if (!p || p->kind != PAT_IS || (c->where_clauses && c->where_clauses[k])) continue;
            const Ty *to = tq_resolve(f, p->as.is_pat.type, tq_map_get(&f->by_stmt, s)), *any = any_error(f);
            if (!to || !any) return TY_CANNOT_TELL;
            const bool is_any = ty_is(to, TY_EXIST) && !to->as.exist.proto_count && !to->as.exist.superclass && !to->as.exist.any_object;
            if (to == any || is_any || dcl_is_known(f->cx, ty_decl(to), DCL_K_NSERROR)) return TY_YES;
            const Dcl *error = dcl_known(f->cx, DCL_K_NSERROR);
            for (const Ty *up = error ? ty_nominal(f->cx, error, NULL, 0) : NULL; up && ty_known(up); up = ty_superclass(f->cx, up, NULL)) {
                if (up == to) all = TY_CANNOT_TELL;
            }
        }
    }
    return all;
}

static const Ty *inner_throws(TqFile *f, const AstStmt *s, bool *known) {
    if (s->kind == STMT_DO) {
        const TyAnswer all = cast_takes_all(f, s);
        *known = all == TY_YES;
        if (all == TY_YES) return NULL;
        if (all == TY_CANNOT_TELL) return TQ_UNKNOWN(f, "it is not known whether a `catch` with a cast takes every error");
    }
    if (s->kind != STMT_FOR_IN) return tq_thrown_by_stmt(f, s, known);
    const TqForIn *l = tq_loop(f, tq_map_get(&f->by_loop, s));
    *known = l != NULL;
    return l ? l->thrown : NULL;
}

/* One type if all agree; `any Error` as soon as two differ. */
static const Ty *thrown_by_sites(TqFile *f, const TqSites *s, bool *known) {
    *known = false;
    const Ty *all = NULL, *any = any_error(f);
    if (!any) return NULL;
    if (s->throws) all = any;
    bool unclear = false;
    for (uint32_t i = 0; i < s->uses.count && all != any; ++i) {
        const Ty *t = NULL;
        if (!site_throws(f, s->uses.items[i], &t)) unclear = true;
        else if (t) all = !all || all == t ? t : any;
    }
    for (uint32_t i = 0; i < s->inner.count && all != any; ++i) {
        bool sure = false;
        const Ty *t = inner_throws(f, s->inner.items[i], &sure);
        if (!sure) unclear = true;
        else if (t) all = !all || all == t ? t : any;
    }
    if (unclear && all != any) return TQ_UNKNOWN(f, "what a call throws is not known");
    *known = true;
    return all;
}

const Ty *tq_thrown_by_stmt(TqFile *f, const AstStmt *s, bool *known) {
    *known = false;
    if (s->kind == STMT_THROW) {
        TqNode *n = tq_node(f, s->as.expr);
        const Ty *t = n ? tq_expr_want(f, n) : NULL;
        *known = t != NULL;
        return t;
    }
    if (s->kind != STMT_DO) return TQ_UNKNOWN(f, "a statement that throws nothing by itself");
    if (s->as.do_stmt.throws_type) {
        const Ty *t = tq_resolve(f, s->as.do_stmt.throws_type, tq_map_get(&f->by_stmt, s));
        *known = t != NULL;
        return t;
    }
    const TqPlace *place = tq_map_get(&f->by_stmt, s);
    if (s->as.do_stmt.catch_count && place && (place->closure || !place->owner)) {
        const Ty *t = any_error(f);
        *known = t != NULL;
        return t;
    }
    const TqSites *sites = tq_map_get(&f->sites, s);
    if (sites) return thrown_by_sites(f, sites, known);
    return TQ_UNKNOWN(f, "a `do` that catches nothing");
}

const Ty *tq_thrown_by_closure(TqFile *f, TqNode *n, bool *known) {
    *known = false;
    const AstExpr *e = n->expr;
    if (e->kind != EXPR_CLOSURE) return TQ_UNKNOWN(f, "not a closure");
    const TqVars *vars = tq_map_get(&f->closure_vars, e);
    if (e->as.closure.throws_type) {
        const Ty *t = tq_resolve(f, e->as.closure.throws_type, vars->place);
        *known = t != NULL;
        return t && ty_is_never(f->cx, t) ? NULL : t;
    }
    if (e->as.closure.is_throws) {
        const Ty *t = any_error(f);
        *known = t != NULL;
        return t;
    }
    const TqSites *sites = tq_map_get(&f->sites, e);
    const Ty *t = sites ? thrown_by_sites(f, sites, known) : NULL;
    return t ? any_error(f) : NULL;
}

const Ty *tq_error_argument(TqFile *f, const AstExpr *e) {
    TqNode *n = tq_node(f, tq_strip(e));
    const Dcl *d = dcl_known(f->cx, DCL_K_NEVER);
    const Ty *never = d ? ty_nominal(f->cx, d, NULL, 0) : NULL;
    if (!n || !never) return TQ_UNKNOWN(f, "what an argument throws is not known");
    if (n->expr->kind != EXPR_CLOSURE) {
        const Ty *t = tq_expr_type(f, n);
        if (!t || t->kind != TY_FUNC) return TQ_UNKNOWN(f, "what an argument throws is not known");
        return t->as.func.thrown ? t->as.func.thrown : never;
    }
    /* Its body cannot be asked yet, since the types in it come from this call. */
    const TqSites *s = tq_map_get(&f->sites, n->expr);
    if (n->expr->as.closure.throws_type || !s) return TQ_UNKNOWN(f, "what a closure throws is not known");
    if (n->expr->as.closure.is_throws || s->throws) return any_error(f);
    if (!s->uses.count && !s->inner.count) return never;
    const TcType *tc = tc_expr_type(f->mod->tc, n->expr);
    bool throws = tc && tc->kind == TC_TY_FUNC && tc->as.func.is_throws && !tc->as.func.thrown;
    return throws ? any_error(f) : TQ_UNKNOWN(f, "what a closure throws is not known");
}

const Ty *tq_thrown_by_binding(TqFile *f, const AstDecl *var, uint32_t index, bool *known) {
    *known = false;
    if (index >= var->as.var_decl.binding_count) return TQ_UNKNOWN(f, "no such binding");
    const TqSites *sites = tq_map_get(&f->sites, &var->as.var_decl.bindings[index]);
    return sites ? thrown_by_sites(f, sites, known) : TQ_UNKNOWN(f, "not an `async let` of this file");
}

/* ---- Isolation ---- */

static bool same_iso(DclIso a, DclIso b) {
    return a.kind == b.kind && (a.kind != DCL_ISO_GLOBAL_ACTOR || a.actor == b.actor) &&
           (a.kind != DCL_ISO_PARAM || a.param == b.param);
}

DclIso tq_place_isolation(TqFile *f, const TqPlace *place) {
    const DclIso unknown = {.kind = DCL_ISO_UNKNOWN};
    if (place->in_child) return (DclIso){.kind = DCL_ISO_NONE};
    if (place->closure) {
        const TqShape *s = tq_shape(f, tq_node(f, place->closure));
        return s ? s->iso : unknown;
    }
    const Dcl *owner = tq_place_owner(f, place);
    if (!owner) return unknown;
    if (owner->kind == DCL_VAR || place->is_default) return tt_iso_of_value(f->cx, owner);
    if (owner->kind != DCL_MODULE) return dcl_isolation(f->cx, owner);
    const Dcl *main_actor = dcl_known(f->cx, DCL_K_MAIN_ACTOR);
    if (!main_actor) return unknown;
    const OneOptions *o = f->cx->options;
    if (o->language_mode < 6 && !o->default_main_actor && !dcl_script_waits(f->cx, f->cx->file)) return (DclIso){.kind = DCL_ISO_NONE};
    return (DclIso){.kind = DCL_ISO_GLOBAL_ACTOR, .actor = ty_nominal(f->cx, main_actor, NULL, 0)};
}

/* The closure with `[self]` or `[unowned self]` runs on that `self`, whatever it is. That of `[weak self]`,
 * `guard let self` or `[self = other]` is not the actor: the language wants an `await` there. NULL: self itself. */
static bool is_same_self(const TqVar *v) {
    if (!v) return true;
    const AstExpr *from = v->kind == TQ_VAR_CAPTURE && !(v->capture->mods & MOD_WEAK) ? v->capture->init : NULL;
    return from && tq_strip(from)->kind == EXPR_SELF;
}

/* Whether the actor of a function in the body of another one is that of the function around it. */
static bool shares_actor(TqFile *f, const Dcl *func) {
    const Ty *t = dcl_is_local_func(func) ? dcl_type(f->cx, func) : NULL;
    return ty_is(t, TY_FUNC) && t->as.func.iso != TY_ISO_PARAM;
}

/* The body whose parameter is the actor that the code runs on. A closure with an isolated parameter runs on what that gets,
 * and so do those inside it that stay where they are. */
static const TqPlace *actor_place(TqFile *f, const TqPlace *at) {
    for (; at->outer; at = at->outer) {
        const TqShape *s = at->closure ? tq_shape(f, tq_node(f, at->closure)) : NULL;
        if (at->closure ? s && s->func.iso == TY_ISO_PARAM : !shares_actor(f, tq_place_owner(f, at))) break;
    }
    return at;
}

/* Is the actor that a local function keeps the one that the code around its call runs on? */
static bool is_on_same_actor(TqFile *f, const TqNode *n, DclIso here, DclIso there, const Dcl *func) {
    if (!same_iso(here, there)) return false;
    const TqPlace *at = actor_place(f, n->place);
    while (shares_actor(f, func)) func = func->parent;
    return !at->closure && tq_place_owner(f, at) == func;
}

/* Is the member used on the actor that the code around runs on? */
static bool on_this_actor(TqFile *f, const TqRef *r, const TqNode *n, DclIso here) {
    const AstExpr *e = n->expr;
    if (e->kind == EXPR_CALL) e = tq_strip(e->as.call.callee);
    if (r->base == TQ_BASE_SELF || r->base == TQ_BASE_SUPER) {
        if (here.kind != DCL_ISO_SELF) return false;
        const TqNode *name = tq_node(f, e->kind == EXPR_MEMBER ? tq_strip(e->as.member.base) : e);
        return name && is_same_self(name->self_var) && (!r->self || r->self->kind == DCL_PARAM || name->self_var);
    }
    const AstExpr *base = e->kind == EXPR_SUBSCRIPT ? e->as.call.callee : e->kind == EXPR_MEMBER ? e->as.member.base : NULL;
    if (base) base = tq_strip(base);
    const TqNode *actor = base && (base->kind == EXPR_SELF || base->kind == EXPR_IDENT) ? tq_node(f, base) : NULL;
    if (!actor) return false;
    if (here.kind == DCL_ISO_SELF) return base->kind == EXPR_SELF && is_same_self(actor->var);
    const TqPlace *body = actor_place(f, n->place);
    if (!actor->var || actor->var->sub != here.param) return false;
    if (body->closure) return actor->var->kind == TQ_VAR_CLOSURE_PARAM && actor->var->closure == body->closure;
    return actor->var->kind == TQ_VAR_PARAM && actor->var->decl == body->owner_ast;
}

/* Is this expression the actor that the code around runs on? */
static bool names_this_actor(TqFile *f, const AstExpr *e, const TqNode *n, DclIso here) {
    const TqRef by_name = {.base = TQ_BASE_EXPR};
    const AstExpr member = {.kind = EXPR_MEMBER, .as.member.base = (AstExpr *)(uintptr_t)e};
    const TqNode around = {.expr = &member, .place = n->place};
    return (here.kind == DCL_ISO_SELF || here.kind == DCL_ISO_PARAM) && on_this_actor(f, &by_name, &around, here);
}

/* What the isolated parameter gets: NULL if it is not known. */
static const AstExpr *isolated_value(TqFile *f, const TqCall *c, uint32_t number, bool *is_default) {
    const DclParam *params;
    uint32_t count;
    if (number >= c->arg_count) return NULL;
    const TqArg *a = &c->args[number];
    *is_default = a->kind == TQ_ARG_DEFAULT;
    if (a->kind == TQ_ARG_VALUE && a->count == 1) return tq_strip(a->exprs[0]);
    if (!*is_default || c->kind != TQ_CALL_FUNC || !dcl_params(f->cx, c->callee.decl, &params, &count) || number >= count) return NULL;
    return params[number].expr ? tq_strip(params[number].expr) : NULL;
}

/* A callee with an isolated parameter runs on the actor that it gets. nil is no actor and `#isolation` the one around:
 * no hop. An async callee hops by itself, so for it the answer only tells whose actor it is. Measured. */
static uint32_t isolated_param(const TyFunc *func) {
    uint32_t i = 0;
    while (i + 1 < func->param_count && !func->params[i].isolated) ++i;
    return i;
}

static bool hops_to_argument(TqFile *f, TqNode *n, DclIso here, DclIso there, bool *out) {
    bool is_default = false;
    const TqCall *c = tq_expr_call(f, n);
    if (!c) return false;
    const AstExpr *e = isolated_value(f, c, there.param, &is_default);
    if (!e) return TQ_NO(f, "the actor that a call gets is not known");
    if (e->kind == EXPR_NIL || (e->kind == EXPR_POUND_EXPR && sv_eq_cstr(e->as.pound.name, "#isolation"))) return true;
    /* Whatever actor the default gives, an async callee goes there itself, and the code around comes back in any case. */
    if (is_default && c->func_type->as.func.async) return true;
    if (is_default) return TQ_NO(f, "the default of an isolated parameter that is not `#isolation`");
    if (names_this_actor(f, e, n, here)) return true;
    const TyFunc *func = &c->func_type->as.func;
    TqNode *actor = tq_node(f, e);
    const Ty *type = actor ? tq_expr_type(f, actor) : NULL;
    if (!type) return false;
    if (here.kind == DCL_ISO_GLOBAL_ACTOR && type == here.actor)
        return func->async || TQ_NO(f, "a call that gets the global actor of the code around");
    if (!func->async && ty_wrapped(f->cx, func->params[there.param].type))
        return TQ_NO(f, "a call that waits for an actor that may be missing");
    *out = true;
    return true;
}

/* Nobody else has the object yet in an init, or any more in a deinit, so their `self` is no other actor. */
static bool owns_object(TqFile *f, const TqNode *n, const TqRef *r) {
    const Dcl *owner = n->place->closure ? NULL : tq_place_owner(f, n->place);
    if (!owner || (owner->kind != DCL_INIT && owner->kind != DCL_DEINIT) || (r->decl->flags & DCL_F_STATIC)) return false;
    DclStorage st;
    const DclIso inside = {.kind = DCL_ISO_SELF};
    return r->decl->kind == DCL_VAR && dcl_storage(f->cx, r->decl, &st) && st.stored && on_this_actor(f, r, n, inside);
}

/* Is the property read where it stands? What the language allows without `await` is. Under one, language mode 6 lets
 * only a Sendable value come over; mode 5 goes to the actor for the others. */
static bool is_read_in_place(TqFile *f, const TqNode *n, const TqRef *r, bool *out) {
    const Dcl *d = r->decl;
    const GenSig *sig = NULL;
    *out = dcl_is_shared_memory(f->cx, d) || (!n->awaited && owns_object(f, n, r));
    if (!*out || !n->awaited || f->cx->options->language_mode >= 6) return true;
    const Ty *type = dcl_type(f->cx, d);
    if (ty_known(type) && dcl_sig(f->cx, dcl_nominal(f->cx, d), &sig)) {
        const TyAnswer is = dcl_sendable(f->cx, type, sig).answer;
        if (is == TY_YES) return true;
        if (is == TY_NO) {
            *out = false;
            return true;
        }
    }
    return TQ_NO(f, "whether a property that is awaited is Sendable is not known");
}

static bool needs_hop(TqFile *f, TqNode *n, const TqRef *r, DclIso here, DclIso there, bool *out) {
    *out = false;
    if (there.kind == DCL_ISO_GLOBAL_ACTOR ? !same_iso(here, there) : there.kind == DCL_ISO_SELF) {
        bool in_place = false;
        if (!is_read_in_place(f, n, r, &in_place)) return false;
        if (in_place) return true;
    }
    if ((there.kind == DCL_ISO_SELF || there.kind == DCL_ISO_PARAM) && shares_actor(f, r->decl)) {
        /* An async one goes to its actor itself. */
        if (r->decl->flags & DCL_F_ASYNC || is_on_same_actor(f, n, here, there, r->decl)) return true;
        return TQ_NO(f, "a call of a local function of an actor from elsewhere");
    }
    switch (there.kind) {
        case DCL_ISO_NONE: case DCL_ISO_CALLER: return true;
        case DCL_ISO_GLOBAL_ACTOR:
            /* Everybody reads a constant of top-level code where he is (measured, modes 5 and 6). */
            *out = !same_iso(here, there) && !(r->decl->flags & DCL_F_LET && dcl_is_script_variable(f->cx, r->decl));
            if (!*out || !there.maybe) return true;
            if (n->awaited) return TQ_NO(f, "an initial value may need the actor");
            *out = false;                                    /* else the language would want an `await` */
            return true;
        case DCL_ISO_SELF:
            *out = (here.kind != DCL_ISO_SELF && here.kind != DCL_ISO_PARAM) || !on_this_actor(f, r, n, here);
            return true;
        case DCL_ISO_PARAM: return hops_to_argument(f, n, here, there, out);
        default: return tq_unknown_dcl(f, r->decl, "the isolation of a declaration is not known") != NULL;
    }
}

static const char *actor_text(TqFile *f, DclIso iso) {
    return iso.kind == DCL_ISO_GLOBAL_ACTOR ? ty_str(f->cx, iso.actor) : iso.kind == DCL_ISO_NONE ? "no actor" : "an actor of its own";
}

static bool no_await(TqFile *f, DclIso here, DclIso there) {
    return TQ_NO(f, one_printf(f->cx->arena, "a hop where nothing is awaited: from %s to %s", actor_text(f, here), actor_text(f, there)));
}

static bool waits(TqFile *f, const TqPlace *place) {
    const TqShape *s = place->closure ? tq_shape(f, tq_node(f, place->closure)) : NULL;
    if (place->closure) return s && s->func.async;
    const Dcl *owner = tq_place_owner(f, place);
    return owner && (owner->flags & DCL_F_ASYNC);
}

/* Without `await` the language allows no hop, so the two would contradict. Measured: where the language only warns, a body
 * that is async goes there all the same, which is an error in language mode 6, and one that is not uses the thing where it
 * is. So it is in a closure for a function from before concurrency, too. `used`: NULL for a value. */
static bool settle_hop(TqFile *f, const TqNode *n, const Dcl *used, DclIso here, TqHop *out) {
    if (!out->needed || n->awaited) return true;
    const bool async = waits(f, n->place);
    const TqShape *around = n->place->closure ? tq_shape(f, tq_node(f, n->place->closure)) : NULL;
    const bool only_warns = used && ((around && around->older) || dcl_isolation_only_warns(f->cx, used));
    if ((async && f->cx->options->language_mode >= 6) || out->to.kind != DCL_ISO_GLOBAL_ACTOR || !only_warns)
        return no_await(f, here, out->to);
    if (!async) out->needed = out->suspends = false;
    return true;
}

/* An optional `@objc` method call (`target?.method?(...)`) is represented as TQ_CALL_VALUE over the unwrapped member;
 * recover that member declaration in Swift 5 mode so pre-concurrency/foreign isolation rules still apply to it. */
static const Dcl *optional_callee_decl(TqFile *f, const TqNode *n) {
    if (f->cx->options->language_mode >= 6 || !n->expr || n->expr->kind != EXPR_CALL) return NULL;
    const AstExpr *callee = tq_strip(n->expr->as.call.callee);
    if (!callee || callee->kind != EXPR_OPTIONAL_CHAIN) return NULL;
    do {
        callee = tq_strip(callee->as.unary.inner);
    } while (callee && callee->kind == EXPR_OPTIONAL_CHAIN);
    if (!callee || callee->kind != EXPR_MEMBER) return NULL;
    TqNode *cn = tq_node(f, callee);
    const TqRef *ref = cn ? tq_expr_ref(f, cn) : NULL;
    return ref && ref->decl && ref->decl->kind == DCL_FUNC ? ref->decl : NULL;
}

bool tq_use_hop(TqFile *f, TqNode *n, TqHop *out) {
    *out = (TqHop){0};
    DclIso here = tq_place_isolation(f, n->place);
    if (here.kind == DCL_ISO_UNKNOWN) return TQ_NO(f, "the isolation of a body is not known");
    const TqRef *r = NULL;
    bool async = false;
    /* `(x)`, and `x as T` where x is a T already, are a read of x. */
    const AstExpr *read = tq_strip(n->expr);
    while (read->kind == EXPR_CAST && sv_eq_cstr(read->as.cast.op, "as")) read = tq_strip(read->as.cast.expr);
    n = tq_node(f, read);
    if (!n) return TQ_NO(f, "an expression outside of every body");
    if (n->expr->kind == EXPR_CALL || n->expr->kind == EXPR_SUBSCRIPT || n->expr->kind == EXPR_BINARY ||
        n->expr->kind == EXPR_PREFIX || n->expr->kind == EXPR_POSTFIX || n->expr->kind == EXPR_ASSIGN) {
        const TqCall *c = tq_expr_call(f, n);
        if (!c) return false;
        if (c->kind == TQ_CALL_CAST) return true;
        async = c->func_type->as.func.async;
        out->can_throw = c->can_throw;
        if (c->kind == TQ_CALL_VALUE) {
            const TyFunc *func = &c->func_type->as.func;
            if (func->iso == TY_ISO_ERASED) *out = (TqHop){.to.kind = DCL_ISO_ERASED, .needed = true, .can_throw = c->can_throw};
            if (func->iso == TY_ISO_PARAM) {
                out->to = (DclIso){.kind = DCL_ISO_PARAM, .param = isolated_param(func)};
                if (!hops_to_argument(f, n, here, out->to, &out->needed)) return false;
            }
            if (func->iso == TY_ISO_GLOBAL_ACTOR)
                out->to = (DclIso){.kind = DCL_ISO_GLOBAL_ACTOR, .actor = func->global_actor};
            if (func->iso == TY_ISO_GLOBAL_ACTOR) out->needed = !same_iso(here, out->to);
            out->suspends = async || out->needed;
            return settle_hop(f, n, optional_callee_decl(f, n), here, out);
        }
        r = &c->callee;
        const Dcl *get = subscript_getter(f, c);
        if (get) {
            async = (get->flags & DCL_F_ASYNC) != 0;
            out->can_throw = (get->flags & DCL_F_THROWS) != 0;
        }
    } else if (n->expr->kind == EXPR_SELF && !n->var) {
        return true;                                    /* a parameter of the body */
    } else {
        r = tq_expr_ref(f, n);
        if (!r) return false;
        if (r->decl->kind != DCL_VAR) return true;
        const TqVar *child = n->var;
        const AstDecl *async_decl = NULL;
        uint32_t async_index = 0;
        if (child && child->kind == TQ_VAR_BINDING && (child->decl->mods & MOD_ASYNC)) {
            async_decl = child->decl;
            async_index = child->binding_index;
        } else if (!child && r->decl->ast && (r->decl->ast->kind == DECL_LET || r->decl->ast->kind == DECL_VAR) &&
                   (r->decl->ast->mods & MOD_ASYNC)) {
            uint32_t sub = r->decl->sub;
            if (binding_of_sub(r->decl->ast, &sub, &async_index)) async_decl = r->decl->ast;
        }
        if (async_decl) {
            /* Its value comes from a child task. */
            bool known = false;
            const Ty *thrown = tq_thrown_by_binding(f, async_decl, async_index, &known);
            if (!known) return false;
            out->can_throw = thrown != NULL;
            out->suspends = true;
            return n->awaited || TQ_NO(f, "an `async let` that is not awaited");
        }
        const Dcl *get = dcl_accessor(f->cx, r->decl, DCL_GET);
        async = get && (get->flags & DCL_F_ASYNC);
        out->can_throw = get && (get->flags & DCL_F_THROWS);
        if (dcl_is_in_code(r->decl)) {
            out->suspends = async;
            return !async || n->awaited || TQ_NO(f, "an async getter where nothing is awaited");
        }
    }
    out->to = dcl_isolation(f->cx, r->decl);
    if (!needs_hop(f, n, r, here, out->to, &out->needed)) return false;
    out->suspends = async || out->needed;
    return settle_hop(f, n, r->decl, here, out);
}

/* ---- Closures ---- */

/* Parentheses around a closure change nothing. */
static TqNode *outside_parens(TqNode *n) {
    TqNode *at = n;
    while (at->role == TQ_ROLE_TUPLE && at->parent && tq_strip(at->parent->expr) == n->expr) at = at->parent;
    return at;
}

/* The type that the place of a closure wants, or NULL: `b ? { 1 } : { 2 }` and `(f: { 1 }, 2)` have it from around them, not
 * from what they are themselves. False: the place wants something unknown. */
static bool wanted_around(TqFile *f, TqNode *n, const Ty **out) {
    *out = NULL;
    if (tq_wants_nothing(n)) return true;
    TqNode *at = tq_around_parens(n);
    if (at->role == TQ_ROLE_BRANCH && at->parent) return wanted_around(f, at->parent, out);
    if (at->role != TQ_ROLE_TUPLE || !at->parent) return (*out = tq_expr_want(f, at)) != NULL;
    const Ty *whole;
    if (!wanted_around(f, at->parent, &whole)) return false;
    while (whole && ty_wrapped(f->cx, whole)) whole = ty_wrapped(f->cx, whole);
    if (whole && whole->kind == TY_TUPLE && whole->as.tuple.count == at->parent->expr->as.tuple.elem_count)
        return (*out = tq_tuple_part(f, at->parent, whole, at->index)) != NULL;
    return true;
}

/* The function type that the place of a closure wants, or NULL. False: the place wants something unknown. */
static bool closure_context(TqFile *f, TqNode *n, const TyFunc **out) {
    const Ty *want;
    *out = NULL;
    if (!wanted_around(f, n, &want)) return false;
    if (!want) return true;
    while (ty_wrapped(f->cx, want)) want = ty_wrapped(f->cx, want);
    if (want->kind == TY_FUNC) *out = &want->as.func;
    return true;
}

/* The parameter that a closure is the argument of. */
static const DclParam *closure_param(TqFile *f, const TqNode *n) {
    const TqCall *c = n->role == TQ_ROLE_ARG && n->parent ? tq_expr_call(f, n->parent) : NULL;
    const DclParam *params = NULL;
    uint32_t count = 0;
    if (!c || c->kind != TQ_CALL_FUNC || n->index >= n->parent->to_param_count) return NULL;
    if (!dcl_params(f->cx, c->callee.decl, &params, &count)) return NULL;
    /* A parameter pack has one parameter per argument in the type of the call. */
    for (uint32_t p = 0, at = n->parent->to_param[n->index]; p < count && p < c->arg_count; ++p) {
        const uint32_t takes = c->args[p].kind == TQ_ARG_PACK ? c->args[p].count : 1;
        if (at < takes) return &params[p];
        at -= takes;
    }
    return NULL;
}

static bool closure_attrs(TqFile *f, TqNode *n, TyFunc *func, TqShape *s) {
    const AstAttrList *attrs = &n->expr->as.closure.attrs;
    const Dcl *scope = tq_place_owner(f, n->place);
    for (uint32_t i = 0; i < attrs->count; ++i) {
        const Dcl *d = NULL;
        DclAttr kind = scope ? dcl_attr(f->cx, &attrs->items[i], scope, f->cx->file, &d) : DCL_ATTR_UNKNOWN;
        StrView name = attrs->items[i].name;
        if (name.len && name.ptr[0] == '@') name = sv_make(name.ptr + 1, name.len - 1);
        if (kind == DCL_ATTR_GLOBAL_ACTOR && d) {
            func->iso = TY_ISO_GLOBAL_ACTOR;
            func->global_actor = ty_nominal(f->cx, d, NULL, 0);
        } else if (kind == DCL_ATTR_BUILT_IN && sv_eq_cstr(name, "Sendable")) {
            func->sendable = true;
        } else if (kind == DCL_ATTR_BUILT_IN && sv_eq_cstr(name, "concurrent")) {
            s->concurrent = true;
        } else {
            return TQ_NO(f, "an attribute of a closure");
        }
    }
    return true;
}

/* `pairs.map { k, v in }`: the place wants a function of one tuple, and the closure has a parameter for each part of it,
 * so none for `()`. The closure is a function of so many values; the tree converts it. */
static bool takes_parts(const TyFunc *want, uint32_t count) {
    if (!want || want->param_count != 1 || count == 1) return false;
    const TyParam *p = &want->params[0];
    if (p->own == TY_OWN_INOUT || p->variadic || p->isolated || !ty_is(p->type, TY_TUPLE)) return false;
    return p->type->as.tuple.count == count;
}

/* What the checker found for a parameter of a closure with `count` of them. It writes the parts as one tuple too. */
static const TcType *param_found(TqFile *f, const TcType *found, uint32_t count, uint32_t i) {
    if (!found) return NULL;
    if (found->as.func.param_count == count) return found->as.func.params[i].type;
    const TcType *tuple = found->as.func.param_count == 1 ? found->as.func.params[0].type : NULL;
    if (tuple) tuple = tc_resolve(f->mod->tc, (TcType *)(uintptr_t)tuple);
    return tuple && tuple->kind == TC_TY_TUPLE && tuple->as.tuple.count == count ? tuple->as.tuple.elems[i].type : NULL;
}

static bool closure_params(TqFile *f, TqNode *n, const TqVars *vars, const TcType *found, const TyFunc *want,
                           TyFunc *func) {
    const AstExpr *e = n->expr;
    const bool parts = takes_parts(want, vars->params.count);
    uint32_t count = want && !parts ? want->param_count : vars->params.count;
    if (vars->params.count != count) return TQ_NO(f, "a closure whose parameters are not those of its place");
    TyParam *params = ONE_NEW_N(f->cx->arena, TyParam, count + 1);
    for (uint32_t i = 0; i < count; ++i) {
        const AstType *written = i < e->as.closure.param_count ? e->as.closure.params[i].type : NULL;
        const TcType *seen = param_found(f, found, count, i);
        bool left_out = false;
        if (parts) {
            params[i].type = want->params[0].type->as.tuple.elems[i].type;
        } else if (want) {
            params[i] = want->params[i];
            if (written && ast_has_specifier(written, "sending")) params[i].sending = true;
            if (written && params[i].type && params[i].type->kind == TY_TUPLE) {
                TyParam wp = {0};
                if (tq_resolve_param(f, written, vars->place, &wp, &left_out) && wp.type &&
                    wp.type->kind == TY_TUPLE && wp.type->as.tuple.count == params[i].type->as.tuple.count) {
                    bool same_types = true;
                    for (uint32_t k = 0; k < wp.type->as.tuple.count; ++k)
                        same_types &= wp.type->as.tuple.elems[k].type == params[i].type->as.tuple.elems[k].type;
                    if (same_types) params[i].type = wp.type;
                }
            }
            if (params[i].autoclosure) return TQ_NO(f, "a closure with an autoclosure parameter");
        } else if (written && (tq_resolve_param(f, written, vars->place, &params[i], &left_out) || !left_out)) {
            if (!params[i].type) return false;
            if (params[i].own != TY_OWN_INOUT && (params[i].own || params[i].sending || params[i].autoclosure))
                return TQ_NO(f, "a closure parameter with a specifier");
            if (params[i].isolated) {
                if (func->iso == TY_ISO_GLOBAL_ACTOR) return TQ_NO(f, "a closure with an actor and an isolated parameter");
                func->iso = TY_ISO_PARAM;
            }
        } else {
            params[i].type = seen ? tq_type_of(f, seen, n->place) : NULL;
            if (found && found->as.func.param_count == count && found->as.func.params[i].is_inout)
                params[i].own = TY_OWN_INOUT;
        }
        if (!params[i].type) return false;
        if (!want && written) params[i].variadic = e->as.closure.params[i].is_variadic;
        if (found && !(seen && tq_agrees(f, params[i].type, seen)))
            return TQ_NO(f, "the checker found another type for a closure");
    }
    func->params = params;
    func->param_count = count;
    return true;
}

/* What the parameter says that a closure is the argument of; nothing for a closure that stands elsewhere or goes to a
 * function value, whose type may say `sending`: stock does not look at that (measured). */
bool tq_closure_place(TqFile *f, TqNode *n, DclParam *out) {
    *out = (DclParam){0};
    const TqNode *at = outside_parens(n);
    if (at->role != TQ_ROLE_ARG) return true;
    const TqCall *c = tq_expr_call(f, at->parent);
    if (!c) return false;
    if (c->kind != TQ_CALL_FUNC) return true;
    const DclParam *p = closure_param(f, at);
    if (!p) return TQ_NO(f, "the parameter for a closure is not known");
    *out = *p;
    return true;
}

/* `DispatchQueue.main.async { }` puts its closure on the main actor. The closure also asks at run time whether it is there. */
static bool is_for_main_queue(const TqNode *n) {
    const TqNode *at = outside_parens((TqNode *)(uintptr_t)n);
    return at->role == TQ_ROLE_ARG && tc_is_for_main_queue(at->parent->expr);
}

/* Whether a closure is the argument of a function from before concurrency. */
static bool is_for_older(TqFile *f, TqNode *n) {
    const TqNode *at = outside_parens(n);
    const TqCall *c = at->role == TQ_ROLE_ARG && at->parent->expr->kind == EXPR_CALL ? tq_expr_call(f, at->parent) : NULL;
    if (!c || c->kind != TQ_CALL_FUNC) return false;
    return dcl_is_from_before_concurrency(f->cx, c->callee.decl);
}

/* What is written in front of the parameters of a closure: an actor, or @Sendable. */
static bool names_actor(TqFile *f, const TqNode *n) {
    const Dcl *scope = tq_place_owner(f, n->place), *d;
    const AstAttrList *attrs = &n->expr->as.closure.attrs;
    for (uint32_t i = 0; scope && i < attrs->count; ++i)
        if (dcl_attr(f->cx, &attrs->items[i], scope, f->cx->file, &d) == DCL_ATTR_GLOBAL_ACTOR) return true;
    return false;
}

static bool says_sendable(const AstExpr *closure) {
    const AstAttrList *attrs = &closure->as.closure.attrs;
    for (uint32_t i = 0; i < attrs->count; ++i)
        if (sv_eq_cstr(attrs->items[i].name, "@Sendable") || sv_eq_cstr(attrs->items[i].name, "Sendable")) return true;
    return false;
}

/* A closure in language mode 5 says it if it is made async or @Sendable by itself, or names an actor. One for a function from
 * before concurrency only does the last, and a function type that wants an async closure does nothing. Measured. */
static bool code_uses_concurrency(TqFile *f, const TqPlace *place, bool *out) {
    *out = false;
    for (const TqPlace *at = place; at && !*out; at = at->outer) {
        if (at->closure) {
            TqNode *n = tq_node(f, at->closure);
            const TqShape *s = tq_shape(f, n);
            if (!s) return false;
            *out = names_actor(f, n) || (!is_for_older(f, n) && (s->func.sendable || tc_closure_waits(at->closure)));
            continue;
        }
        const Dcl *d = tq_place_owner(f, at);
        if (!d) return false;
        /* The initial value of a variable stands beside it, also that of a lazy one. */
        const Dcl *var = d->kind == DCL_ACCESSOR ? d->parent : d;
        const bool is_lazy = d->kind == DCL_ACCESSOR && var->ast && var->ast->kind == DECL_VAR && var->ast->as.var_decl.bindings[0].is_lazy;
        *out = dcl_uses_concurrency(f->cx, at->is_initial || is_lazy ? var->parent : d);
    }
    return true;
}

/* As stock has it (measured in the language modes 5 and 6): a closure stays on the actor of the code around it, unless it
 * is @Sendable or goes to a `sending` parameter; there only if the parameter hands on the actor. An actor that is a value
 * has to be used in the closure for that: the tree, which knows the captures, has the last word (tb_closure.c). */
static bool closure_isolation(TqFile *f, TqNode *n, TyFunc *func, TqShape *s) {
    const TqShape *outer = n->place->closure ? tq_shape(f, tq_node(f, n->place->closure)) : NULL;
    s->older = (outer && outer->older) || is_for_older(f, n);
    if (s->concurrent) {
        if (!func->async) return TQ_NO(f, "@concurrent on a closure that is not async");
        if (func->iso == TY_ISO_GLOBAL_ACTOR) {                  /* a conversion follows, without a thunk (measured) */
            func->iso = TY_ISO_NONE;
            func->global_actor = NULL;
        }
        if (func->iso != TY_ISO_NONE && func->iso != TY_ISO_ERASED) return TQ_NO(f, "a @concurrent closure for a function of an actor");
        return s->iso.kind == DCL_ISO_NONE || TQ_NO(f, "a @concurrent closure with an actor");
    }
    if (func->iso != TY_ISO_GLOBAL_ACTOR && is_for_main_queue(n)) {
        const Dcl *main_actor = dcl_known(f->cx, DCL_K_MAIN_ACTOR);
        if (!main_actor) return TQ_NO(f, "the main actor is not known");
        /* There it is @Sendable only if it is written so or the code around it uses concurrency (measured). */
        if (func->sendable && !says_sendable(n->expr) && !one_has_6(f->cx->options, "StrictConcurrency") &&
            !code_uses_concurrency(f, n->place, &func->sendable)) return false;
        func->iso = TY_ISO_GLOBAL_ACTOR;                         /* a conversion follows */
        func->global_actor = ty_nominal(f->cx, main_actor, NULL, 0);
    }
    if (s->iso.kind == DCL_ISO_GLOBAL_ACTOR) return true;        /* written */
    if (func->iso == TY_ISO_GLOBAL_ACTOR) {
        s->iso = (DclIso){.kind = DCL_ISO_GLOBAL_ACTOR, .actor = func->global_actor};
        return true;
    }
    if (func->iso == TY_ISO_PARAM) {
        s->iso = (DclIso){.kind = DCL_ISO_PARAM, .param = isolated_param(func)};
        return true;
    }
    const bool to_caller = func->iso == TY_ISO_CALLER;
    if (to_caller) s->iso.kind = DCL_ISO_CALLER;
    DclIso around = tq_place_isolation(f, n->place);
    if (around.kind == DCL_ISO_UNKNOWN) return TQ_NO(f, "the isolation around a closure is not known");
    if (around.kind == DCL_ISO_NONE || around.kind == DCL_ISO_CALLER) return true;
    DclParam p;
    if (!tq_closure_place(f, n, &p)) return false;
    if (!p.inherits_actor && (func->sendable || p.sending)) return true;      /* @preconcurrency functions too (measured) */
    /* In language mode 6 stock runs these on no actor, and lets them use what belongs to it all the same (measured). */
    const TqPlace *outermost = n->place;
    while (outermost->outer) outermost = outermost->outer;
    const Dcl *owner = outermost->accessor ? tq_place_owner(f, outermost) : NULL;
    const bool is_lazy = owner && owner->kind == DCL_ACCESSOR && owner->parent->ast &&
                         owner->parent->ast->kind == DECL_VAR && owner->parent->ast->as.var_decl.bindings[0].is_lazy;
    const Dcl *init_owner = outermost->is_initial && !outermost->accessor ? tq_place_owner(f, outermost) : NULL;
    const bool is_script_init = init_owner && dcl_is_script_variable(f->cx, init_owner);
    if (((outermost->is_initial && !is_script_init) || is_lazy) && f->cx->options->language_mode >= 6 &&
        (func->async || func->iso == TY_ISO_ERASED))
        return !to_caller || TQ_NO(f, "a closure for its caller's actor in the initial value of a variable that belongs to an actor");
    if (to_caller) {
        const bool global = around.kind == DCL_ISO_GLOBAL_ACTOR;
        /* There stock makes the closure without a conversion and without going to the actor first (measured). */
        if (global && outside_parens(n)->role == TQ_ROLE_ARG && func->escaping)
            return TQ_NO(f, "an escaping closure for its caller's actor, on an actor");
        func->iso = global ? TY_ISO_GLOBAL_ACTOR : TY_ISO_NONE;  /* a conversion follows */
        func->global_actor = global ? around.actor : NULL;
        s->from_caller = !global;
    }
    s->iso = around;
    s->inherits = true;
    s->keeps = p.keeps_actor;
    return true;
}

/* A closure on an actor that goes straight to a function whose module was not built in language mode 6 asks at its start
 * whether it runs there, since nobody has checked who calls it; what the type of the parameter says does not count. An
 * async one goes there itself. Measured, also that strict checks in mode 5 change nothing on either side. */
static bool closure_checks(TqFile *f, TqNode *n, const TyFunc *func, TqShape *s) {
    if (!one_has_6(f->cx->options, "DynamicActorIsolation") || func->async) return true;
    if (s->iso.kind == DCL_ISO_NONE || s->iso.kind == DCL_ISO_CALLER) return true;
    const TqNode *at = outside_parens(n);
    if (at->role != TQ_ROLE_ARG) return true;
    const TqCall *c = tq_expr_call(f, at->parent);
    if (!c) return false;
    if (c->kind != TQ_CALL_FUNC) return true;
    const uint32_t mode = dcl_built_in(f->cx, c->callee.decl);
    if (!mode) return TQ_NO(f, "the language mode in which a library was built is not known");
    s->checks = mode < 6;
    return true;
}

static TqNode *call_around(const TqNode *n);

static bool make_shape(TqFile *f, TqNode *n, TqShape *s) {
    const AstExpr *e = n->expr;
    const TqVars *vars = tq_map_get(&f->closure_vars, e);
    const TcType *found = tc_inferred_closure(f->mod->tc, e);
    const TyFunc *want = NULL;
    if (found) found = tc_resolve(f->mod->tc, (TcType *)(uintptr_t)found);
    if (found && found->kind != TC_TY_FUNC) found = NULL;
    TqNode *up = call_around(n);
    if (up && up->call_state == TQ_BUSY && !up->call && found) {
        want = NULL;
    } else if (!closure_context(f, n, &want)) {
        return false;
    }
    TyFunc *func = &s->func;
    if (want) *func = *want;
    s->want_thrown = (want && want->thrown && !ty_is_never(f->cx, want->thrown)) ? want->thrown : NULL;
    func->thrown = NULL;
    func->rep = TY_REP_THICK;
    if (!want) func->escaping = true;
    const bool by_param = func->iso == TY_ISO_PARAM;
    const bool erased = func->iso == TY_ISO_ERASED;
    if (!closure_attrs(f, n, func, s) || !closure_params(f, n, vars, found, want, func)) return false;
    if (by_param && func->iso != TY_ISO_PARAM) return TQ_NO(f, "a closure with an actor for a function of an isolated parameter");
    if (erased && func->iso == TY_ISO_GLOBAL_ACTOR) {
        /* `{ @MainActor in ... }` for @isolated(any): the value carries the actor that is written. */
        s->iso = (DclIso){.kind = DCL_ISO_GLOBAL_ACTOR, .actor = func->global_actor};
        func->iso = TY_ISO_ERASED;
        func->global_actor = NULL;
    }
    /* The checker may have looked at the closure last for an overload that takes an async one. */
    func->async |= e->as.closure.is_async || (!want && found && found->as.func.is_async);
    if (e->as.closure.ret_type) {
        bool left_out = false;
        func->result = tq_resolve_open(f, e->as.closure.ret_type, vars->place, &left_out);
        if (left_out) func->result = found ? tq_type_of(f, found->as.func.ret, n->place) : want ? want->result : NULL;
    } else if (!want) func->result = found ? tq_type_of(f, found->as.func.ret, n->place) : NULL;
    if (!func->result) return found != NULL && TQ_NO(f, f->why);
    if (found && !ty_is_void(func->result) && !tq_agrees(f, func->result, found->as.func.ret) &&
        func->result->kind != TY_EXIST && !ty_wrapped(f->cx, func->result))
        return TQ_NO(f, "the checker found another type for a closure");
    return closure_isolation(f, n, func, s) && closure_checks(f, n, func, s);
}

/* A `rethrows` call asks its closures what they throw, and they ask it for their parameters. It has to come first, so
 * that the answers do not depend on who was asked first. */
static TqNode *call_around(const TqNode *n) {
    TqNode *up = n->parent;
    while (up && up->expr->kind != EXPR_CALL && up->expr->kind != EXPR_CLOSURE) up = up->parent;
    return up && up->expr->kind == EXPR_CALL ? up : NULL;
}

static void ask_call_around(TqFile *f, const TqNode *n) {
    TqNode *up = call_around(n);
    if (up && up->call_state == TQ_UNASKED) (void)tq_expr_call(f, up);
}

const TqShape *tq_shape(TqFile *f, TqNode *n) {
    if (!n) return TQ_UNKNOWN(f, "a closure outside of every body");
    if (n->shape_state == TQ_UNASKED) ask_call_around(f, n);
    if (n->shape_state == TQ_BUSY) return TQ_UNKNOWN(f, "a closure whose type depends on itself");
    if (n->shape_state == TQ_UNASKED) {
        TqNode *up = call_around(n);
        const bool waiting = up && up->call_state == TQ_BUSY && !up->call;
        n->shape_state = TQ_BUSY;
        TqShape s = {0};
        if (make_shape(f, n, &s)) {
            TqShape *kept = ONE_NEW(f->cx->arena, TqShape);
            *kept = s;
            n->shape = kept;
            n->shape_state = TQ_DONE;
        } else {
            n->shape_state = waiting ? TQ_UNASKED : TQ_DONE;
        }
    }
    return n->shape;
}

/* A single expression whose value the function does not give back. */
static bool value_dropped(TqFile *f, AstStmt *const *stmts, uint32_t count, const Ty *result, bool *out) {
    *out = false;
    if (count != 1 || stmts[0]->kind != STMT_EXPR || !ty_is_void(result)) return true;
    TqNode *n = tq_node(f, stmts[0]->as.expr);
    if (n && (tq_is_yield(f, n) || tq_is_discard(f, n))) return true;
    const Ty *t = n ? tq_expr_type(f, n) : NULL;
    if (!t) return false;
    *out = !ty_is_void(t);
    return true;
}

static bool closure_captures(TqFile *f, const TqVars *vars, TqClosure *c) {
    TqCapture *captures = ONE_NEW_N(f->cx->arena, TqCapture, vars->captures.count + 1);
    for (uint32_t i = 0; i < vars->captures.count; ++i) {
        captures[i].inner = tq_var_dcl(f, vars->captures.items[i]);
        captures[i].type = tq_var_type(f, vars->captures.items[i]);
        if (!captures[i].inner || !captures[i].type) return false;
    }
    c->captures = captures;
    c->capture_count = vars->captures.count;
    return true;
}

/* What the checker checked in place of a body with a result builder. `builder`: the declarations say that there is one;
 * `inherits`: it can also come from a requirement, which only the checker looks for. */
static bool built_body(TqFile *f, AstStmt *const **body, uint32_t *count, const void *owner, bool builder, bool inherits) {
    const char *why = NULL;
    switch (tc_built_body(f->mod->tc, tc_body_key(*body, *count, owner), body, count, &why)) {
        case TC_BODY_PLAIN: return builder ? TQ_NO(f, "the checker found no result builder for a body") : true;
        case TC_BODY_RETURNS: return true;
        case TC_BODY_REFUSED: return TQ_NO(f, why);
        case TC_BODY_BUILT: break;
    }
    if (!builder && !inherits) return TQ_NO(f, "the checker found a result builder that no declaration states");
    return one_use(f->cx, ONE_TREE, ONE_CAP_BUILDERS, (*body)[0]->loc) || TQ_NO(f, "result builders are not open yet");
}

static const TqClosure *find_closure(TqFile *f, TqNode *n) {
    if (n->expr->kind != EXPR_CLOSURE) return TQ_UNKNOWN(f, "not a closure");
    const TqShape *s = tq_shape(f, n);
    if (!s) return NULL;
    const DclParam *p = closure_param(f, n);
    const TqVars *vars = tq_map_get(&f->closure_vars, n->expr);
    TqClosure c = {.body = n->expr->as.closure.body, .body_count = n->expr->as.closure.body_count,
                   .param_count = vars->params.count, .inherits_actor = s->inherits, .keeps_actor = s->keeps,
                   .from_caller = s->from_caller, .checks_actor = s->checks, .older = s->older};
    if (!built_body(f, &c.body, &c.body_count, n->expr, p && p->builder, false)) return NULL;
    bool known = false;
    TyFunc func = s->func;
    func.thrown = tq_thrown_by_closure(f, n, &known);
    if (known && func.thrown && !n->expr->as.closure.throws_type && !n->expr->as.closure.is_throws &&
        s->want_thrown && s->want_thrown->kind != TY_EXIST) {
        func.thrown = s->want_thrown;
    }
    if (!known || !closure_captures(f, vars, &c)) return NULL;
    c.type = known_or(f, ty_func(f->cx, &func), "the type of a closure could not be made");
    const Dcl **params = ONE_NEW_N(f->cx->arena, const Dcl *, c.param_count + 1);
    for (uint32_t i = 0; i < c.param_count; ++i)
        if (!(params[i] = tq_var_dcl(f, vars->params.items[i]))) return NULL;
    c.params = params;
    if (!c.type || !value_dropped(f, c.body, c.body_count, func.result, &c.drops_value)) return NULL;
    TqClosure *kept = ONE_NEW(f->cx->arena, TqClosure);
    *kept = c;
    return kept;
}

const TqClosure *tq_closure(TqFile *f, TqNode *n) {
    if (n->closure_state == TQ_BUSY) return TQ_UNKNOWN(f, "a closure that depends on itself");
    if (n->closure_state == TQ_UNASKED) {
        const char *before = tq_open_question(f);
        n->closure_state = TQ_BUSY;
        n->closure = tq_can_answer(f, n->place) ? find_closure(f, n) : NULL;
        n->closure_state = TQ_DONE;
        tq_close_question(f, before, n->closure != NULL);
    }
    tq_remember(f, n, TQ_ASK_CLOSURE, n->closure != NULL);
    return n->closure;
}

/* ---- Bodies ---- */

const Ty *tq_place_result(TqFile *f, const TqPlace *place) {
    if (place->closure) {
        const TqShape *s = tq_shape(f, tq_node(f, place->closure));
        return s ? s->func.result : NULL;
    }
    const Dcl *owner = tq_place_owner(f, place);
    if (!owner) return NULL;
    /* `return nil` in an init that can fail gives no value: see ends_init in tq_checker.c. */
    if (owner->kind == DCL_DEINIT || owner->kind == DCL_INIT) return ty_void(f->cx);
    const Dcl *storage = owner->kind == DCL_ACCESSOR ? owner->parent : owner;
    if (owner->kind == DCL_ACCESSOR && (owner->acc == DCL_ADDRESS || owner->acc == DCL_MUT_ADDRESS)) {
        const Ty *t = dcl_type(f->cx, owner);
        if (t && t->kind == TY_FUNC) t = t->as.func.result;
        return known_or(f, t, "the result of an addressor is not known");
    }
    if (owner->kind == DCL_ACCESSOR && owner->acc != DCL_GET && owner->acc != DCL_BORROW && owner->acc != DCL_MUTATE)
        return ty_void(f->cx);
    const Ty *t = dcl_type(f->cx, storage);
    if (t && storage->kind != DCL_VAR) t = t->kind == TY_FUNC ? t->as.func.result : NULL;
    return known_or(f, t, "the result of a function is not known");
}

static bool has_builder(TqFile *f, const AstAttrList *attrs, const Dcl *d, bool *out) {
    for (uint32_t i = 0; i < attrs->count; ++i) {
        const Dcl *found = NULL;
        DclAttr kind = dcl_attr(f->cx, &attrs->items[i], d->parent ? d->parent : d, d->file, &found);
        if (kind == DCL_ATTR_UNKNOWN) return TQ_NO(f, "an attribute is not known");
        *out |= kind == DCL_ATTR_BUILDER;
    }
    return true;
}

/* The tree of a library declaration has no body; the image keeps another one that has. */
static void tree_with_body(TqFile *f, const Dcl *func, const AstDecl **ast, const AstAccessor **acc) {
    const Dcl *written = func->kind == DCL_ACCESSOR ? func->parent : func;
    *ast = written->ast;
    *acc = func->acc_ast;
    SdkImage *image = dcl_sdk_image(f->cx);
    const AstDecl *full = image && written->image_id ? sdk_ast_with_body(image, written->image_id) : NULL;
    if (!full) return;
    *ast = full;
    if (func->kind != DCL_ACCESSOR || !*acc) return;
    const bool in_binding = full->kind == DECL_VAR || full->kind == DECL_LET;
    const AstPatternBinding *b = in_binding && full->as.var_decl.binding_count ? &full->as.var_decl.bindings[0] : NULL;
    const AstAccessor *all = b ? b->accessors : in_binding ? NULL : full->as.func_decl.accessors;
    const uint32_t count = b ? b->accessor_count : in_binding ? 0 : full->as.func_decl.accessor_count;
    for (uint32_t i = 0; i < count; ++i)
        if (sv_eq(all[i].kind, (*acc)->kind)) *acc = &all[i];
}

const TqBody *tq_body(TqFile *f, const Dcl *func) {
    const AstDecl *ast = NULL;
    const AstAccessor *acc = NULL;
    TqBody b = {0};
    tree_with_body(f, func, &ast, &acc);
    if (func->kind == DCL_ACCESSOR) {
        if (!acc || !acc->has_body) return TQ_UNKNOWN(f, "an accessor that nobody wrote");
        b.stmts = acc->body;
        b.count = acc->body_count;
    } else {
        if (!ast || (ast->kind != DECL_FUNC && ast->kind != DECL_INIT && ast->kind != DECL_DEINIT) ||
            !ast->as.func_decl.has_body)
            return TQ_UNKNOWN(f, "a function without a body");
        b.stmts = ast->as.func_decl.body;
        b.count = ast->as.func_decl.body_count;
    }
    const Dcl *d = func->kind == DCL_ACCESSOR ? func->parent : func;
    if (func->kind == DCL_FUNC || (func->kind == DCL_ACCESSOR && (func->acc == DCL_GET || func->acc == DCL_BORROW))) {
        bool builder = false;
        if (d->ast && !has_builder(f, &d->ast->attrs, d, &builder)) return NULL;
        if (acc && !has_builder(f, &acc->attrs, d, &builder)) return NULL;
        if (!built_body(f, &b.stmts, &b.count, tc_body_owner(ast, acc), builder, true)) return NULL;
    }
    const TqBodyRec *rec = tq_body_rec(f, func);
    const Ty *result = rec ? tq_place_result(f, rec->place) : NULL;
    if (!result || !value_dropped(f, b.stmts, b.count, result, &b.drops_value)) return NULL;
    /* An `if` or `switch` whose branches return by themselves is no value. */
    if (func->kind == DCL_INIT)          /* `init?(…) { nil }` fails; no other expression is the value of an init */
        b.implicit_return = func->flags & DCL_F_FAILABLE && b.count == 1 && b.stmts[0]->kind == STMT_EXPR &&
                            b.stmts[0]->as.expr->kind == EXPR_NIL;
    else b.implicit_return = !ty_is_void(result) && b.count == 1 &&
                             (b.stmts[0]->kind == STMT_EXPR || tb_is_value_stmt(b.stmts[0]));
    TqBody *kept = ONE_NEW(f->cx->arena, TqBody);
    *kept = b;
    return kept;
}

/* Looks for what stands behind one `some` of a declared result in the types of the values that are returned. */
typedef struct Behind {
    TqFile *f;
    const Dcl *owner;
    uint32_t index;
    const Ty *found;
} Behind;

static bool behind_type(Behind *b, const Ty *said, const Ty *have);

static bool behind_types(Behind *b, const Ty *const *said, const Ty *const *have, uint32_t count) {
    for (uint32_t i = 0; i < count; ++i)
        if (!behind_type(b, said[i], have[i])) return false;
    return true;
}

static bool behind_type(Behind *b, const Ty *said, const Ty *have) {
    if (said == have || !(said->flags & TY_HAS_OPAQUE)) return true;
    if (said->kind == TY_OPAQUE && said->as.opaque.owner == b->owner) {
        if (said->as.opaque.index != b->index) return true;
        if (b->found && b->found != have) return TQ_NO(b->f, "the returns of an opaque type do not agree");
        b->found = have;
        return true;
    }
    const Ty *inner = ty_wrapped(b->f->cx, said);
    if (inner && !ty_wrapped(b->f->cx, have)) return behind_type(b, inner, have);
    if (said->kind != have->kind) return TQ_NO(b->f, "the type of a returned value is not made like the declared one");
    switch (said->kind) {
        case TY_NOMINAL:
            if (said->as.nominal.decl != have->as.nominal.decl) break;
            return behind_types(b, said->as.nominal.args, have->as.nominal.args, said->as.nominal.arg_count);
        case TY_TUPLE:
            if (said->as.tuple.count != have->as.tuple.count) break;
            for (uint32_t i = 0; i < said->as.tuple.count; ++i)
                if (!behind_type(b, said->as.tuple.elems[i].type, have->as.tuple.elems[i].type)) return false;
            return true;
        case TY_FUNC:
            if (said->as.func.param_count != have->as.func.param_count) break;
            for (uint32_t i = 0; i < said->as.func.param_count; ++i)
                if (!behind_type(b, said->as.func.params[i].type, have->as.func.params[i].type)) return false;
            return behind_type(b, said->as.func.result, have->as.func.result);
        case TY_METATYPE: return behind_type(b, said->as.inner, have->as.inner);
        default: break;
    }
    return TQ_NO(b->f, "the type of a returned value is not made like the declared one");
}

/* The parts of a literal have types of their own; the literal has the declared one. */
static bool behind_value(Behind *b, const Ty *said, const AstExpr *e) {
    if (!(said->flags & TY_HAS_OPAQUE)) return true;
    e = tq_strip(e);
    const Ty *inner = ty_wrapped(b->f->cx, said);
    if (e->kind == EXPR_NIL && inner) return true;
    if (e->kind == EXPR_TERNARY && said->kind != TY_OPAQUE)
        return behind_value(b, said, e->as.ternary.then_expr) && behind_value(b, said, e->as.ternary.else_expr);
    if (e->kind == EXPR_ARRAY || e->kind == EXPR_DICT || e->kind == EXPR_TUPLE)
        while (inner) said = inner, inner = ty_wrapped(b->f->cx, said);
    if (e->kind == EXPR_ARRAY && ty_decl(said) && ty_decl(said) == dcl_known(b->f->cx, DCL_K_ARRAY)) {
        for (uint32_t i = 0; i < e->as.array.elem_count; ++i)
            if (!behind_value(b, said->as.nominal.args[0], e->as.array.elems[i])) return false;
        return true;
    }
    if (e->kind == EXPR_DICT && ty_decl(said) && ty_decl(said) == dcl_known(b->f->cx, DCL_K_DICTIONARY)) {
        for (uint32_t i = 0; i < e->as.dict.elem_count; ++i)
            if (!behind_value(b, said->as.nominal.args[0], e->as.dict.elems[i].key) ||
                !behind_value(b, said->as.nominal.args[1], e->as.dict.elems[i].value)) return false;
        return true;
    }
    if (e->kind == EXPR_TUPLE && said->kind == TY_TUPLE && said->as.tuple.count == e->as.tuple.elem_count) {
        for (uint32_t i = 0; i < e->as.tuple.elem_count; ++i)
            if (!behind_value(b, said->as.tuple.elems[i].type, e->as.tuple.elems[i].value)) return false;
        return true;
    }
    TqNode *n = tq_node(b->f, e);
    const Ty *t = n ? tq_expr_type(b->f, n) : NULL;
    if (e->kind == EXPR_CALL && inner && (!t || t == said || (t->flags & TY_HAS_OPAQUE))) {
        const TqCall *call = n ? tq_expr_call(b->f, n) : NULL;
        const Dcl *callee = call && call->kind == TQ_CALL_FUNC ? call->callee.decl : NULL;
        const Dcl *home = callee ? dcl_nominal(b->f->cx, callee) : NULL;
        const bool is_opt_map = callee && callee->file == UINT32_MAX && home &&
                                dcl_is_known(b->f->cx, home, DCL_K_OPTIONAL) &&
                                sv_eq_cstr(callee->name, "map");
        const bool is_opt_flatmap = callee && callee->file == UINT32_MAX && home &&
                                    dcl_is_known(b->f->cx, home, DCL_K_OPTIONAL) &&
                                    sv_eq_cstr(callee->name, "flatMap");
        if (is_opt_map || is_opt_flatmap) {
            const AstExpr *cl = e->as.call.trailer_count == 1 && !e->as.call.arg_count ? e->as.call.trailers[0].closure
                              : e->as.call.arg_count == 1 && !e->as.call.trailer_count ? tq_strip(e->as.call.args[0].value)
                                                                                       : NULL;
            cl = cl ? tq_strip(cl) : NULL;
            if (cl && cl->kind == EXPR_CLOSURE) {
                const Ty *want = is_opt_flatmap ? said : inner;
                const TqBodyRec *rec = NULL;
                for (uint32_t i = 0; !rec && i < b->f->bodies.count; ++i)
                    if (b->f->bodies.items[i]->place == n->place->body) rec = b->f->bodies.items[i];
                if (rec) {
                    bool found_any = false;
                    for (uint32_t i = rec->first; i < rec->last; ++i) {
                        const TqNode *rn = b->f->nodes.items[i];
                        if (!rn->place->body || rn->place->body->closure != cl || rn->role != TQ_ROLE_RESULT) continue;
                        found_any = true;
                        if (!behind_value(b, want, rn->expr)) return false;
                    }
                    if (found_any) return true;
                }
            }
        }
    }
    return t && behind_type(b, said, t);
}

/* The returns in each `if #available(...) { }` that stands in the body itself, not deeper. */
typedef struct Returned {
    Arena *arena;
    TqMap within;                   /* returned expression -> number in `versions`, plus one */
    ONE_VEC(uint32_t) versions;
} Returned;

static DsWalk note_return(void *ctx, AstStmt **slot, const DsScope *scope) {
    (void)scope;
    Returned *r = ctx;
    const AstStmt *s = *slot;
    if (s->kind == STMT_RETURN && s->as.expr)
        tq_map_put(r->arena, &r->within, s->as.expr, (void *)(uintptr_t)r->versions.count);
    return DS_GO;
}

static DsWalk skip_decl(void *ctx, AstDecl **slot, const DsScope *scope) { (void)ctx, (void)slot, (void)scope; return DS_SKIP; }
static DsWalk skip_expr(void *ctx, AstExpr **slot, const DsScope *scope) { (void)ctx, (void)slot, (void)scope; return DS_SKIP; }

static bool asks_version(OneCx *cx, const AstStmt *s, uint32_t *version) {
    *version = 0;
    if (s->kind != STMT_IF || !s->as.if_stmt.cond_count) return false;
    for (uint32_t i = 0; i < s->as.if_stmt.cond_count; ++i) {
        const AstCondition *c = &s->as.if_stmt.conds[i];
        uint32_t least;
        bool negated;
        if (c->kind != COND_AVAILABILITY || !tb_available(cx, c, &least, &negated) || negated) return false;
        if (least > *version) *version = least;
    }
    if (*version <= cx->options->min_os) *version = 0;
    return true;
}

static void note_returns(OneCx *cx, const TqBody *body, Returned *r) {
    const DsVisitor v = {.ctx = r, .stmt = note_return, .expr = skip_expr, .decl = skip_decl};
    for (uint32_t i = 0; i < body->count; ++i) {
        const AstStmt *s = body->stmts[i];
        uint32_t version;
        if (!asks_version(cx, s, &version)) continue;
        *ONE_PUSH(r->arena, &r->versions) = version;
        for (uint32_t k = 0; k < s->as.if_stmt.then_count; ++k) {
            AstStmt *slot = s->as.if_stmt.then_body[k];
            (void)ds_walk_stmt(&v, &slot, NULL);
        }
    }
}

static bool opaque_result(TqFile *f, const Dcl *owner, uint32_t index, const DclBehind **out, uint32_t *count) {
    const Ty *declared = dcl_type(f->cx, owner);
    if (declared && owner->kind != DCL_VAR && declared->kind == TY_FUNC) declared = declared->as.func.result;
    if (!declared || !(declared->flags & TY_HAS_OPAQUE)) return TQ_NO(f, "an opaque type that its declaration does not have");
    const Dcl *body = owner->kind == DCL_VAR || owner->kind == DCL_SUBSCRIPT ? dcl_accessor(f->cx, owner, DCL_GET)
        : owner;
    const TqBodyRec *rec = body ? tq_body_rec(f, body) : NULL;
    while (rec && rec->place->is_default) rec = rec->next;
    const TqBody *written = rec ? tq_body(f, body) : NULL;
    if (rec && !written) return false;
    Returned returned = {.arena = f->cx->scratch};
    if (written) note_returns(f->cx, written, &returned);
    /* a body returns it; without one it is the initial value */
    const TqRole role = rec ? TQ_ROLE_RESULT : TQ_ROLE_BINDING;
    if (!rec) rec = tq_body_rec(f, owner);
    DclBehind *all = ONE_NEW_N(f->cx->arena, DclBehind, returned.versions.count + 1u);
    uint32_t found = 0;
    bool same = true;
    for (uint32_t k = 1; k <= returned.versions.count + 1u; ++k) {
        const uint32_t within = k <= returned.versions.count ? k : 0;       /* the other returns come last */
        Behind b = {.f = f, .owner = owner, .index = index};
        for (uint32_t i = rec ? rec->first : 0; rec && i < rec->last; ++i) {
            const TqNode *n = f->nodes.items[i];
            if (n->place->body != rec->place || n->role != role) continue;
            if ((uint32_t)(uintptr_t)tq_map_get(&returned.within, n->expr) != within) continue;
            if (!behind_value(&b, declared, n->expr)) return false;
        }
        if (!b.found) continue;
        all[found++] = (DclBehind){b.found, within ? returned.versions.items[within - 1u] : 0};
        same &= b.found == all[0].type;
    }
    if (!found || (!same && all[found - 1u].version)) return TQ_NO(f, "what is behind an opaque type is not known");
    if (same) all[0].version = 0;
    *out = all;
    *count = same ? 1 : found;
    return true;
}

/* The opaque results that a type leads to, each looked at once. */
typedef struct Circle {
    TqFile *f;
    const Dcl *owner;
    uint32_t index;
    ONE_VEC(const Ty *) seen;
} Circle;

static bool leads_back(Circle *c, const Ty *t);

static bool lead_back(Circle *c, const Ty *const *types, uint32_t count) {
    for (uint32_t i = 0; i < count; ++i) if (leads_back(c, types[i])) return true;
    return false;
}

static bool leads_back(Circle *c, const Ty *t) {
    if (!t || !(t->flags & TY_HAS_OPAQUE)) return false;
    switch (t->kind) {
        case TY_NOMINAL: return lead_back(c, t->as.nominal.args, t->as.nominal.arg_count);
        case TY_PACK: return lead_back(c, t->as.pack.elems, t->as.pack.count);
        case TY_METATYPE: return leads_back(c, t->as.inner);
        case TY_TUPLE:
            for (uint32_t i = 0; i < t->as.tuple.count; ++i) if (leads_back(c, t->as.tuple.elems[i].type)) return true;
            return false;
        case TY_FUNC:
            for (uint32_t i = 0; i < t->as.func.param_count; ++i) if (leads_back(c, t->as.func.params[i].type)) return true;
            return leads_back(c, t->as.func.result);
        case TY_OPAQUE: break;
        default: return false;
    }
    const Dcl *owner = t->as.opaque.owner;
    if (owner == c->owner && t->as.opaque.index == c->index) return true;
    if (t->as.opaque.subs && lead_back(c, t->as.opaque.subs->types, t->as.opaque.subs->sig->param_count)) return true;
    for (uint32_t i = 0; i < c->seen.count; ++i)
        if (c->seen.items[i]->as.opaque.owner == owner && c->seen.items[i]->as.opaque.index == t->as.opaque.index) return false;
    *ONE_PUSH(c->f->cx->scratch, &c->seen) = t;
    const DclBehind *behind;
    uint32_t count;
    if (owner->file != c->owner->file || !opaque_result(c->f, owner, t->as.opaque.index, &behind, &count)) return false;
    for (uint32_t i = 0; i < count; ++i) if (leads_back(c, behind[i].type)) return true;
    return false;
}

bool tq_opaque_result(TqFile *f, const Dcl *owner, uint32_t index, const DclBehind **out, uint32_t *count) {
    if (!opaque_result(f, owner, index, out, count)) return false;
    Circle c = {.f = f, .owner = owner, .index = index};
    for (uint32_t i = 0; i < *count; ++i)
        if (leads_back(&c, (*out)[i].type)) return TQ_NO(f, "an opaque type that is defined by itself");
    return true;
}

/* ---- Patterns and loops ---- */

const Ty *tq_pattern_ty(TqFile *f, const TqPatternRec *p) {
    if (p->var) return tq_var_type(f, p->var);
    return tq_type_of(f, tc_pattern_type(f->mod->tc, p->pattern), p->place);
}

const Dcl *tq_pattern_case_of(TqFile *f, const TqPatternRec *p) {
    if (p->match) return TQ_UNKNOWN(f, "a pattern that is compared with a value");
    if (p->pattern->kind == PAT_EXPR) {
        TqNode *n = tq_node(f, tq_strip(p->pattern->as.expr_pat.expr));
        const TqRef *r = n ? tq_expr_ref(f, n) : NULL;
        return r && r->decl && r->decl->kind == DCL_CASE ? r->decl : TQ_UNKNOWN(f, "a pattern that names no case");
    }
    /* `catch E.a(let n)` says what the value, an `any Error`, has to be. */
    const AstPattern *named = p->pattern->kind == PAT_ENUM_CASE && p->pattern->as.enum_case.type ? p->pattern : NULL;
    const Ty *t = tq_pattern_ty(f, p);
    if (t && named && (!ty_decl(t) || ty_decl(t)->kind != DCL_ENUM)) t = tq_resolve(f, named->as.enum_case.type, p->place);
    const Dcl *type = t ? ty_decl(t) : NULL;
    /* `catch E.a` looks for an E in any Error. */
    const AstType *written = p->pattern->kind == PAT_ENUM_CASE ? p->pattern->as.enum_case.type : NULL;
    if (written && !(t && ty_wrapped(f->cx, t) && type && type->kind == DCL_ENUM)) {
        const Ty *named = tq_resolve(f, written, p->place);
        if (!named) return NULL;
        if (ty_decl(named) != type) type = ty_decl(named);
    }
    /* `.a` against an Optional is its own case if it has one, else a case of what is in it. */
    for (;;) {
        DclList cases = {0};
        if (!type || type->kind != DCL_ENUM || !dcl_cases(f->cx, type, &cases))
            return TQ_UNKNOWN(f, "the enum of a pattern is not known");
        for (uint32_t i = 0; i < cases.count; ++i) {
            const DclParam *params = NULL;
            uint32_t count = 0;
            if (p->pattern->kind == PAT_ENUM_CASE) {
                if (sv_eq(cases.items[i]->name, p->pattern->as.enum_case.case_name.name)) return cases.items[i];
            } else if (p->pattern->kind == PAT_OPTIONAL && dcl_params(f->cx, cases.items[i], &params, &count) && count) {
                return cases.items[i];
            }
        }
        t = t && ty_decl(t) == type ? ty_wrapped(f->cx, t) : NULL;
        type = t ? ty_decl(t) : NULL;
        if (!type || type->kind != DCL_ENUM) break;
    }
    return TQ_UNKNOWN(f, "a pattern that names no case of its type");
}

/* The type of a requirement without parameters, for Self = `self`. */
static const Ty *requirement_on(TqFile *f, const Dcl *d, const Ty *self, const GenSig *in) {
    const GenSig *sig = NULL;
    const Ty *t = d ? dcl_type(f->cx, d) : NULL;
    if (!t || t->kind != TY_FUNC || !dcl_sig(f->cx, d, &sig) || !sig || sig->param_count != 1)
        return TQ_UNKNOWN(f, "a requirement of a loop is not known");
    const Substs *subs = ty_substs(f->cx, sig, &self, in);
    return known_or(f, subs ? ty_subst(f->cx, t, subs, in) : NULL, "a type of a loop is not known");
}

const TqForIn *tq_loop(TqFile *f, const TqLoopRec *l) {
    const AstStmt *s = l->stmt;
    const GenSig *in = tq_place_sig(f, l->place);
    TqNode *n = tq_node(f, s->as.for_in.sequence);
    TqForIn r = {.is_async = s->as.for_in.is_await, .sequence_type = n ? tq_expr_type(f, n) : NULL};
    if (!r.sequence_type) return NULL;
    bool known = false;
    if (ty_wrapped(f->cx, r.sequence_type) && tq_may_force(f, tq_node(f, tq_strip(n->expr)), &known))
        r.sequence_type = ty_wrapped(f->cx, r.sequence_type);       /* an Optional is no sequence */
    const Dcl *proto = dcl_known(f->cx, r.is_async ? DCL_K_ASYNC_SEQUENCE : DCL_K_SEQUENCE);
    if (!proto || ty_conforms(f->cx, r.sequence_type, proto, in, &r.sequence) != TY_YES)
        return TQ_UNKNOWN(f, "a loop over something that is no known sequence");
    r.make_iterator = dcl_known(f->cx, r.is_async ? DCL_K_MAKE_ASYNC_ITERATOR : DCL_K_MAKE_ITERATOR);
    r.next = dcl_known(f->cx, r.is_async ? DCL_K_ASYNC_NEXT : DCL_K_NEXT);
    if (r.is_async) {
        const Dcl *isolated = dcl_known(f->cx, DCL_K_ASYNC_NEXT_ISOLATED);
        if (isolated && dcl_introduced(f->cx, isolated) <= f->cx->options->min_os) r.next = isolated;
    }
    const Ty *make = requirement_on(f, r.make_iterator, r.sequence_type, in);
    if (!make) return NULL;
    r.iterator_type = make->as.func.result;
    const Ty *next = requirement_on(f, r.next, r.iterator_type, in);
    if (!next) return NULL;
    r.element_type = ty_wrapped(f->cx, next->as.func.result);
    if (!r.element_type) return TQ_UNKNOWN(f, "the elements of a loop are not known");
    if (!tq_agrees(f, r.element_type, tc_for_in_element_type(f->mod->tc, s)))
        return TQ_UNKNOWN(f, "the checker found other elements for a loop");
    /* Without `try` the loop throws nothing, whatever next() says. */
    r.thrown = s->as.for_in.is_try ? next->as.func.thrown : NULL;
    r.iso = tq_place_isolation(f, l->place);
    if (r.is_async && r.iso.kind == DCL_ISO_UNKNOWN) return TQ_UNKNOWN(f, "the isolation of a body is not known");
    TqForIn *kept = ONE_NEW(f->cx->arena, TqForIn);
    *kept = r;
    return kept;
}

/* ---- Key paths ---- */

typedef ONE_VEC(TqKeyPathPart) Parts;

static bool key_path_member(TqFile *f, const TqNode *n, const TcKeyPathComponent *c, const Ty *base, TqKeyPathPart *p) {
    const TcDeclRef *d = &c->decl;
    const GenSig *in = tq_place_sig(f, n->place);
    if (d->kind == TC_REF_SELF) {
        p->kind = TQ_KP_SELF;
        p->type = base;
        return true;
    }
    if (d->kind == TC_REF_TUPLE_ELEMENT) {
        if (base->kind != TY_TUPLE || d->index >= base->as.tuple.count) return TQ_NO(f, "an element of a tuple");
        p->kind = TQ_KP_TUPLE;
        p->index = d->index;
        p->type = base->as.tuple.elems[d->index].type;
        return true;
    }
    if (d->kind != TC_REF_PROPERTY) return TQ_NO(f, "a part of a key path that is no property");
    TqUse use = {.name = d->name, .kind = d->kind, .is_static = d->is_static, .base = base, .place = n->place};
    p->kind = TQ_KP_MEMBER;
    p->ref.decl = d->declaration ? tq_source_decl(f, d->declaration, d->name) : tq_library_decl(f, d, &use);
    if (!p->ref.decl || !tq_set_base(f, n, &p->ref, TQ_BASE_EXPR, base) ||
        !tq_substs(f, p->ref.decl, base, NULL, NULL, n->place, &p->ref.subs))
        return false;
    const Ty *t = dcl_type(f->cx, p->ref.decl);
    p->type = tq_result_of(f, ty_known(t) ? ty_subst(f->cx, t, p->ref.subs, in) : NULL, base);
    if (!p->type) return TQ_NO(f, "the type of a declaration is not known");
    return tq_agrees(f, p->type, c->type) || TQ_NO(f, "the checker found another type in a key path");
}

static bool key_path_index(TqFile *f, TqNode *n, const TcType *found, const Ty *base, TqKeyPathPart *p) {
    n->part_base = base;
    const TqCall *c = tq_expr_call(f, n);
    if (!c) return false;
    p->kind = TQ_KP_SUBSCRIPT;
    p->ref = c->callee;
    p->args = c->args;
    p->arg_count = c->arg_count;
    p->type = tq_result_of(f, c->func_type->as.func.result, base);
    if (!p->type) return TQ_NO(f, "the type of a declaration is not known");
    return tq_agrees(f, p->type, found) || TQ_NO(f, "the checker found another type in a key path");
}

static bool key_path_part(TqFile *f, const TqNode *n, uint32_t i, const Ty *base, TqKeyPathPart *p) {
    const AstKeyPathComp *c = &n->expr->as.keypath.comps[i];
    TqNode *index = tq_map_get(&f->by_expr, c);
    if (index || c->kind == KEYPATH_SUBSCRIPT) {
        const TcKeyPathComponent *found = tc_keypath_component_decl(f->mod->tc, n->expr, i);
        return found && index ? key_path_index(f, index, found->type, base, p) : TQ_NO(f, "the checker did not understand a key path");
    }
    if (c->kind == KEYPATH_MEMBER) {
        const TcKeyPathComponent *found = tc_keypath_component_decl(f->mod->tc, n->expr, i);
        return found ? key_path_member(f, n, found, base, p) : TQ_NO(f, "the checker did not understand a key path");
    }
    if (c->kind != KEYPATH_OPTIONAL_CHAIN && c->kind != KEYPATH_FORCE_UNWRAP)
        return TQ_NO(f, "a key path with a call");
    p->kind = c->kind == KEYPATH_OPTIONAL_CHAIN ? TQ_KP_CHAIN : TQ_KP_FORCE;
    p->type = ty_wrapped(f->cx, base);
    return p->type || TQ_NO(f, "something is unwrapped that is no Optional");
}

typedef enum Reach { READS = 0, WRITES_PLACE, WRITES_OBJECT } Reach;

/* What can still be written behind a part, as stock has it: a setter that leaves its base alone writes an object. */
static bool reach_of(TqFile *f, const TqNode *n, const TqKeyPathPart *p, const Ty *base, Reach *reach) {
    DclStorage s = {0};
    if (p->kind != TQ_KP_MEMBER && p->kind != TQ_KP_SUBSCRIPT) return true;
    if (!dcl_storage(f->cx, p->ref.decl, &s)) return TQ_NO(f, "how a variable is stored is not known");
    const bool object = s.set_nonmutating || base->kind == TY_METATYPE || ty_is_class(f->cx, base, tq_place_sig(f, n->place));
    if (!s.settable || !tq_may_set(f, n, p->ref.decl)) *reach = READS;
    else if (object) *reach = WRITES_OBJECT;
    return true;
}

static Reach reach_by_class(TqFile *f, const Dcl *key_path) {
    return key_path == dcl_known(f->cx, DCL_K_REFERENCE_WRITABLE_KEY_PATH) ? WRITES_OBJECT
         : key_path == dcl_known(f->cx, DCL_K_WRITABLE_KEY_PATH) ? WRITES_PLACE : READS;
}

/* A member of a T! is asked of the T, as if a `!` stood there. NULL: nothing of that kind. */
static const Ty *forced_before(TqFile *f, const AstKeyPathComp *c, const Parts *parts) {
    const TqKeyPathPart *last = parts->count ? &parts->items[parts->count - 1] : NULL;
    const bool asks = c->kind == KEYPATH_MEMBER || c->kind == KEYPATH_SUBSCRIPT;
    return asks && last && last->ref.decl && last->ref.decl->flags & DCL_F_IUO ? ty_wrapped(f->cx, last->type) : NULL;
}

static const TqKeyPath *find_key_path(TqFile *f, TqNode *n, const Ty *root) {
    const AstExpr *e = n->expr;
    if (e->kind != EXPR_KEYPATH) return TQ_UNKNOWN(f, "not a key path");
    TqKeyPath k = {0};
    TcType *found = tc_expr_type(f->mod->tc, e);
    if (found) found = tc_resolve(f->mod->tc, found);
    if (found && found->kind == TC_TY_FUNC) {
        k.as_function = true;
        if (found->as.func.param_count == 1) {
            const Ty *p = tq_key_path_root(f, found->as.func.params[0].type, n->place, root);
            if (p && found->as.func.params[0].is_variadic) {
                const Dcl *array = dcl_known(f->cx, DCL_K_ARRAY);
                p = array ? ty_nominal(f->cx, array, &p, 1) : NULL;
            }
            k.root = p;
        }
    } else {
        n->path_type = k.type = tq_type_of(f, found, n->place);
        if (!k.type) return NULL;
        if (k.type->kind == TY_EXIST && k.type->as.exist.superclass) k.type = k.type->as.exist.superclass;
        if (k.type->kind != TY_NOMINAL || k.type->as.nominal.arg_count != 2)
            return TQ_UNKNOWN(f, "a key path without its root or value");
        k.root = k.type->as.nominal.args[0];
        /* The checker may omit labels when a closure destructures an
         * element. An implicit key path takes the parameter's full root. */
        if (ty_is(root, TY_TUPLE) && k.root != root && k.type == n->path_type &&
            tq_same_without_tuple_labels(f->cx, k.root, root)) {
            const Ty *args[2] = {root, k.type->as.nominal.args[1]};
            k.root = root;
            n->path_type = k.type = ty_nominal(f->cx, ty_decl(k.type), args, 2);
        }
    }
    if (!k.root) return NULL;
    Parts parts = {0};
    const Ty *at = k.root;
    bool chained = false;
    Reach reach = WRITES_PLACE;
    for (uint32_t i = 0; i < e->as.keypath.comp_count; ++i) {
        /* The first names may still belong to the type. */
        const TcKeyPathComponent *c = tc_keypath_component_decl(f->mod->tc, e, i);
        if (!parts.count && c && c->decl.kind == TC_REF_TYPE) continue;
        const Ty *inside = forced_before(f, &e->as.keypath.comps[i], &parts);
        if (inside) {
            *ONE_PUSH(f->cx->arena, &parts) = (TqKeyPathPart){.kind = TQ_KP_FORCE, .type = inside};
            at = inside;
        }
        TqKeyPathPart *p = ONE_PUSH(f->cx->arena, &parts);
        if (!key_path_part(f, n, i, at, p)) return NULL;
        chained |= p->kind == TQ_KP_CHAIN;
        if (!reach_of(f, n, p, at, &reach)) return NULL;
        at = p->type;
    }
    if (chained && !ty_wrapped(f->cx, at)) {
        at = ty_optional(f->cx, at);
        *ONE_PUSH(f->cx->arena, &parts) = (TqKeyPathPart){.kind = TQ_KP_WRAP, .type = at};
    }
    k.value = at;
    if (chained || k.as_function) reach = READS;
    if (k.type && k.type->as.nominal.args[1] != at) return TQ_UNKNOWN(f, "the parts of a key path do not give its value");
    if (k.type && reach_by_class(f, ty_decl(k.type)) > reach)
        return TQ_UNKNOWN(f, "the checker has a key path write what cannot be written here");
    const Ty *args[2] = {k.root, k.value};
    const Dcl *key_path = dcl_known(f->cx, reach == WRITES_OBJECT ? DCL_K_REFERENCE_WRITABLE_KEY_PATH
                                         : reach == WRITES_PLACE ? DCL_K_WRITABLE_KEY_PATH : DCL_K_KEY_PATH);
    k.type = key_path ? ty_nominal(f->cx, key_path, args, 2) : NULL;
    if (!k.type) return TQ_UNKNOWN(f, "KeyPath is missing");
    k.parts = parts.items;
    k.part_count = parts.count;
    TqKeyPath *kept = ONE_NEW(f->cx->arena, TqKeyPath);
    *kept = k;
    return kept;
}

const TqKeyPath *tq_key_path(TqFile *f, TqNode *n) {
    return tq_key_path_for(f, n, NULL);
}

const TqKeyPath *tq_key_path_for(TqFile *f, TqNode *n, const Ty *root) {
    if (n->kp_state == TQ_BUSY) return TQ_UNKNOWN(f, "a key path that depends on itself");
    if (n->kp_state == TQ_UNASKED) {
        const char *before = tq_open_question(f);
        n->kp_state = TQ_BUSY;
        n->key_path = tq_can_answer(f, n->place) ? find_key_path(f, n, root) : NULL;
        n->kp_state = TQ_DONE;
        tq_close_question(f, before, n->key_path != NULL);
    }
    tq_remember(f, n, TQ_ASK_KEY_PATH, n->key_path != NULL);
    return n->key_path;
}
