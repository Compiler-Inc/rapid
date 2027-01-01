/* ck_places.c: where the words of a written type may stand, and where types, stored values and accessors may. All of it is
 * said by the text and the names around it, not by what a type means; ck_check_function_words needs the names. */
#include "ck.h"
#include "dcl_in.h"
#include "desugar.h"
#include "expand_internal.h"

#include <string.h>

#define TEXT(s) (int)(s).len, (s).ptr

static bool is_word(StrView have, const char *want) { return sv_eq_cstr(have, want); }

/* ---- Words in types ---- */

typedef enum Place {
    AT_PARAM = 0, AT_VARIADIC, AT_FUNC_PARAM,           /* of a declaration, `T...` of one, of a function type */
    AT_VALUE,                                           /* a variable or a result */
    AT_PAYLOAD, AT_ALIAS, AT_CAST,
    IN_OPTIONAL, IN_ANY, INSIDE
} Place;

typedef struct Words {
    OneCx *cx;
    const AstType *func;            /* the parameter that is looked at belongs to this function type */
} Words;

static const AstAttr *attr_of(const AstType *t, const char *name) {
    for (uint32_t i = 0; t->kind == TYPE_ATTRIBUTED && i < t->as.attributed.attrs.count; i++)
        if (is_word(t->as.attributed.attrs.items[i].name, name)) return &t->as.attributed.attrs.items[i];
    return NULL;
}

static bool has_specifier(const AstType *t, const char *word) {
    for (uint32_t i = 0; t && t->kind == TYPE_ATTRIBUTED && i < t->as.attributed.specifier_count; i++)
        if (is_word(t->as.attributed.specifiers[i], word)) return true;
    return false;
}

/* `((T))` and words in front of it. */
static const AstType *bare(const AstType *t) {
    for (;;) {
        t = dcl_plain_type(t);
        if (!t || t->kind != TYPE_TUPLE || t->as.tuple.elem_count != 1 || t->as.tuple.elems[0].label.len) return t;
        t = t->as.tuple.elems[0].type;
    }
}

static bool is_convention(StrView args) {
    static const char *const known[] = {"swift", "block", "c", "thin", "witness_method"};
    uint32_t from = 0, to = 0;
    while (from < args.len && (args.ptr[from] == '(' || args.ptr[from] == ' ')) from++;
    for (to = from; to < args.len && dcl_is_word_char(args.ptr[to]); to++) {}
    for (size_t i = 0; i < sizeof known / sizeof *known; i++)
        if (is_word((StrView){args.ptr + from, to - from}, known[i])) return true;
    return to == from;                                                       /* not understood: another rule's concern */
}

static void check_words(const Words *w, const AstType *t, Place place) {
    OneCx *cx = w->cx;
    const AstAttr *a;
    const AstType *of = bare(t);
    const bool param = place == AT_PARAM || place == AT_FUNC_PARAM;
    if (!of) return;
    if (has_specifier(t, "inout") && place != AT_CAST) {
        if (place == AT_VARIADIC) (void)ck_error(cx, t->loc, "attr_not_on_variadic_parameters", "'inout' must not be used on variadic parameters");
        else if (!param) (void)ck_error(cx, t->loc, "attr_only_on_parameters", "'inout' may only be used on parameters");
    }
    if (of->kind == TYPE_FUNC && !of->as.func.is_async) {
        if ((a = attr_of(t, "@concurrent")))
            (void)ck_error(cx, a->loc, "execution_behavior_type_attr_only_on_async", "cannot use '@concurrent' on non-async function type");
        if (has_specifier(t, "nonisolated"))
            (void)ck_error(cx, t->loc, "nonisolated_nonsending_only_on_async", "cannot use 'nonisolated(nonsending)' on non-async function type");
    }
    if ((a = attr_of(t, "@convention")) && !is_convention(a->raw_args))
        (void)ck_error(cx, a->loc, "unsupported_convention", "convention '%.*s' not supported",
                       a->raw_args.len > 2 ? (int)a->raw_args.len - 2 : 0, a->raw_args.ptr + 1);
    if (place == AT_CAST) return;
    if ((a = attr_of(t, "@escaping")) && !param) {
        if (place == IN_OPTIONAL) (void)ck_error(cx, a->loc, "escaping_optional_type_argument", "closure is already escaping in optional type argument");
        else (void)ck_error(cx, a->loc, "escaping_non_function_parameter", "'@escaping' may only be used in function parameter position");
    } else if (a && (of->kind == TYPE_OPTIONAL || of->kind == TYPE_IUO)) {
        (void)ck_error(cx, a->loc, "escaping_optional_type_argument", "closure is already escaping in optional type argument");
    }
    if (!(a = attr_of(t, "@autoclosure"))) return;
    if (place == AT_VALUE || place >= IN_OPTIONAL)
        (void)ck_error(cx, a->loc, "attr_only_on_parameters", "'@autoclosure' may only be used on parameters");
    else if (of->kind == TYPE_FUNC && of->as.func.param_count)
        (void)ck_error(cx, a->loc, "autoclosure_function_input_nonunit", "argument type of '@autoclosure' parameter must be '()'");
}

static void check_labels(OneCx *cx, const AstType *t) {
    const AstTupleTypeElem *e = t->as.tuple.elems;
    const uint32_t count = t->as.tuple.elem_count;
    if (count == 1 && e[0].label.len && !is_word(e[0].label, "_"))
        (void)ck_error(cx, t->loc, "tuple_single_element", "cannot create a single-element tuple with an element label");
    for (uint32_t i = 1; i < count; i++) {
        if (!e[i].label.len || is_word(e[i].label, "_")) continue;
        for (uint32_t k = 0; k < i; k++)
            if (sv_eq(e[k].label, e[i].label)) {
                (void)ck_error(cx, t->loc, "tuple_duplicate_label", "cannot create a tuple with a duplicate element label");
                return;
            }
    }
}

static void look(const Words *w, const AstType *t, Place place) {
    if (!t || !t->loc.line) return;
    OneCx *cx = w->cx;
    switch (t->kind) {
        case TYPE_NAMED:
            look(w, t->as.named.base, INSIDE);
            for (uint32_t i = 0; i < t->as.named.generic_arg_count; i++) look(w, t->as.named.generic_args[i], INSIDE);
            break;
        case TYPE_IUO:
            if (place == AT_VARIADIC || place == AT_FUNC_PARAM || place == AT_ALIAS || place == AT_CAST ||
                place == IN_OPTIONAL || place == INSIDE)
                (void)ck_error(cx, t->loc, "iuo_invalid_here", "using '!' is not allowed here");
            look(w, t->as.unary.inner, IN_OPTIONAL);
            break;
        case TYPE_OPTIONAL: look(w, t->as.unary.inner, IN_OPTIONAL); break;
        case TYPE_ARRAY: case TYPE_PACK_EXPANSION: case TYPE_PACK_ELEMENT: case TYPE_SUPPRESSED: look(w, t->as.unary.inner, INSIDE); break;
        case TYPE_DICT:
            look(w, t->as.dict.key, INSIDE);
            look(w, t->as.dict.value, INSIDE);
            break;
        case TYPE_INLINE_ARRAY: look(w, t->as.inline_array.elem_type, INSIDE); break;
        case TYPE_TUPLE: {
            check_labels(cx, t);
            const AstType *one = t->as.tuple.elem_count == 1 && !t->as.tuple.elems[0].label.len ? t->as.tuple.elems[0].type : NULL;
            const AstType *plain = one ? dcl_plain_type(one) : NULL;
            /* Parentheses change nothing, but `(T!)` is no `T!` any more. */
            if (one) look(w, one, plain && plain->kind == TYPE_IUO && place != AT_CAST ? INSIDE : place);
            for (uint32_t i = 0; !one && i < t->as.tuple.elem_count; i++) look(w, t->as.tuple.elems[i].type, INSIDE);
            break;
        }
        case TYPE_FUNC: {
            const Words in = {cx, t};
            for (uint32_t i = 0; i < t->as.func.param_count; i++)
                look(&in, t->as.func.params[i], t->as.func.params[i] && t->as.func.params[i]->is_variadic ? AT_VARIADIC : AT_FUNC_PARAM);
            look(w, t->as.func.ret_type, INSIDE);
            break;
        }
        case TYPE_OPAQUE:
            if (w->func)
                (void)ck_error(cx, t->loc, "opaque_type_in_parameter", "'some' cannot appear in parameter position in parameter type of a function type");
            else if (place == AT_ALIAS)
                (void)ck_error(cx, t->loc, "unsupported_opaque_type", "'some' types are only permitted in properties, subscripts, and functions");
            look(w, t->as.unary.inner, IN_ANY);
            break;
        case TYPE_EXISTENTIAL: look(w, t->as.unary.inner, IN_ANY); break;
        case TYPE_COMPOSITION:
            for (uint32_t i = 0; i < t->as.comp.type_count; i++) look(w, t->as.comp.types[i], IN_ANY);
            break;
        case TYPE_METATYPE: look(w, t->as.metatype.base, INSIDE); break;
        case TYPE_ATTRIBUTED:
            check_words(w, t, place);
            look(w, t->as.attributed.inner, place);
            break;
        default: break;
    }
}

static void look_at_params(const Words *w, const AstParam *params, uint32_t count) {
    for (uint32_t i = 0; i < count; i++) {
        const AstParam *p = &params[i];
        look(w, p->type, p->is_variadic ? AT_VARIADIC : AT_PARAM);
        if (p->default_val && has_specifier(p->type, "inout"))
            (void)ck_error(w->cx, p->type->loc, "cannot_provide_default_value_inout", "cannot provide default value to inout parameter '%.*s'", TEXT(p->name.name));
    }
}

/* ---- Accessors beside values ---- */

static void check_accessors(OneCx *cx, const AstDecl *d) {
    for (uint32_t i = 0; i < d->as.var_decl.binding_count; i++) {
        const AstPatternBinding *b = &d->as.var_decl.bindings[i];
        const AstAccessor *observes = NULL, *reads = NULL;
        bool sets_up = false, writes = false;
        if (!b->has_accessor_block || !b->accessor_count) continue;
        for (uint32_t k = 0; k < b->accessor_count; k++) {
            const AstAccessor *a = &b->accessors[k];
            if (is_word(a->kind, "willSet") || is_word(a->kind, "didSet")) observes = observes ? observes : a;
            else if (is_word(a->kind, "init")) sets_up = true;
            else if (is_word(a->kind, "get")) reads = a;
            else writes = true;
        }
        if (observes && (reads || writes) && b->type)
            (void)ck_error(cx, observes->loc, "observing_accessor_conflicts_with_accessor", "'%.*s' cannot be provided together with a %s",
                           TEXT(observes->kind), reads ? "getter" : "setter");
        else if (!observes && b->init && b->type && !sets_up)
            (void)ck_error(cx, b->pattern ? b->pattern->loc : d->loc, "getset_init", "variable with getter/setter cannot have an initial value");
    }
}

/* ---- Places inside of generic code ---- */

static bool has_opaque(const AstType *t) {
    t = bare(t);
    if (!t) return false;
    switch (t->kind) {
        case TYPE_OPAQUE: return true;
        case TYPE_OPTIONAL: case TYPE_IUO: case TYPE_ARRAY: return has_opaque(t->as.unary.inner);
        default: return false;
    }
}

static bool has_params(const AstDecl *f) {
    if (f->as.func_decl.generics.param_count) return true;
    for (uint32_t i = 0; i < f->as.func_decl.param_count; i++)
        if (has_opaque(f->as.func_decl.params[i].type)) return true;
    return false;
}

/* Whether every generic parameter of `type` is constrained by a same-type clause in `w`. */
static bool constrains_all_params(OneCx *cx, const Dcl *type, const AstWhereClause *w) {
    const GenSig *sig = NULL;
    if (!w->req_count || !dcl_sig(cx, type, &sig) || !sig || !sig->param_count) return false;
    uint32_t fixed = 0;
    StrView seen[16];
    for (uint32_t i = 0; i < w->req_count; i++) {
        if (w->reqs[i].kind != REQ_SAME_TYPE) continue;
        const AstType *lhs = dcl_plain_type(w->reqs[i].lhs);
        if (!lhs || lhs->kind != TYPE_NAMED || lhs->as.named.base) continue;
        const StrView name = lhs->as.named.name.name;
        bool dup = false;
        for (uint32_t k = 0; k < fixed && k < 16; k++)
            if (sv_eq(seen[k], name)) dup = true;
        if (!dup && fixed < 16) seen[fixed++] = name;
        else if (!dup) fixed++;
    }
    return fixed >= sig->param_count;
}

/* `d`, a type or an extension, and what is around it: does code in there have generic parameters? NO too where it is not
 * known: with `where T == Int` none may be left. */
static bool is_generic_type(OneCx *cx, const Dcl *d) {
    for (; d && d->kind != DCL_MODULE; d = d->parent) {
        AstGenericClause own;
        AstWhereClause where;
        const Dcl *type = d->kind == DCL_EXTENSION ? dcl_nominal(cx, d) : d;
        if (d->kind == DCL_EXTENSION) {
            if (type && type->kind == DCL_PROTOCOL) return true;
            /* `extension Set<Int>` leaves none either. */
            for (const AstType *t = d->ast ? dcl_plain_type(d->ast->as.type_decl.ext_type) : NULL; t && t->kind == TYPE_NAMED; t = dcl_plain_type(t->as.named.base))
                if (t->as.named.generic_arg_count) return false;
            const AstType *extended = type && d->ast ? dcl_plain_type(d->ast->as.type_decl.ext_type) : NULL;
            /* An alias can say the arguments: `typealias Ints = Set<Int>`. */
            if (!extended || extended->kind != TYPE_NAMED || !sv_eq(extended->as.named.name.name, type->name)) return false;
            (void)dcl_own_generics(d, &own, &where);
            if (type && constrains_all_params(cx, type, &where)) return false;
            return is_generic_type(cx, type);
        }
        if (type->kind == DCL_PROTOCOL || (dcl_own_generics(type, &own, &where), own.param_count)) return true;
    }
    return false;
}

static bool is_function(const AstDecl *d) {
    return d->kind == DECL_FUNC || d->kind == DECL_INIT || d->kind == DECL_DEINIT || d->kind == DECL_SUBSCRIPT;
}

static bool is_generic_place(OneCx *cx, const DsScope *scope) {
    for (const DsScope *s = scope; s; s = s->parent) {
        const AstDecl *d = s->decl;
        if (!d || s->accessor || s->closure) continue;
        if (is_function(d) && d->kind != DECL_DEINIT && has_params(d)) return true;
        const Dcl *type = is_function(d) ? NULL : dcl_of_ast(cx, d, 0);
        if (type && (dcl_is_type(type) || type->kind == DCL_PROTOCOL || type->kind == DCL_EXTENSION) && !dcl_rec(type)->local) return is_generic_type(cx, type);
        if ((d->kind == DECL_STRUCT || d->kind == DECL_ENUM || d->kind == DECL_CLASS || d->kind == DECL_ACTOR) && d->as.type_decl.generics.param_count) return true;
    }
    return false;
}

static void check_nested(OneCx *cx, const AstDecl *d, const DsScope *scope) {
    const AstIdent *name = &d->as.type_decl.name;
    const DsScope *body = scope;
    while (body && !body->accessor && !body->closure && !body->decl) body = body->parent;
    if (!body) return;
    if (!body->accessor && !body->closure && body->decl->kind == DECL_PROTOCOL) {
        (void)ck_error(cx, name->loc, "unsupported_type_nested_in_protocol", "type '%.*s' cannot be nested in protocol '%.*s'", TEXT(name->name),
                       TEXT(body->decl->as.type_decl.name.name));
        return;
    }
    if ((!body->accessor && !body->closure && !is_function(body->decl)) || !is_generic_place(cx, scope)) return;
    if (body->closure)
        (void)ck_error(cx, name->loc, "unsupported_type_nested_in_generic_closure", "type '%.*s' cannot be nested in closure in generic context", TEXT(name->name));
    else
        (void)ck_error(cx, name->loc, "unsupported_type_nested_in_generic_function", "type '%.*s' cannot be nested in a generic function", TEXT(name->name));
}

/* Not computed: without accessors, or with observers only. */
static bool is_stored(const AstDecl *d) {
    for (uint32_t i = 0; i < d->as.var_decl.binding_count; i++) {
        const AstPatternBinding *b = &d->as.var_decl.bindings[i];
        if (b->has_accessor_block && !b->accessor_count) return false;
        for (uint32_t k = 0; k < b->accessor_count; k++)
            if (!is_word(b->accessors[k].kind, "willSet") && !is_word(b->accessors[k].kind, "didSet")) return false;
    }
    return true;
}

static bool is_built_in(OneCx *cx, const AstAttr *a, const DsScope *scope) {
    const Dcl *what = NULL;
    const DclAttr role = dcl_attr_at(cx, a, one_walk_scope(cx, scope), cx->file, one_walk_in_body(scope), &what);
    return role == DCL_ATTR_BUILT_IN || role == DCL_ATTR_GLOBAL_ACTOR;
}

static void check_static(OneCx *cx, const AstDecl *d, const DsScope *scope) {
    const AstDecl *around = scope && !scope->accessor && !scope->closure ? scope->decl : NULL;
    const bool of_type = (d->mods & (MOD_STATIC | MOD_CLASS)) != 0, member = around && !is_function(around);
    if ((d->mods & MOD_LAZY) && d->kind == DECL_VAR && (!scope || (member && of_type))) {
        (void)ck_error(cx, ck_word(cx, d, "lazy"), "lazy_on_already_lazy_global", "'lazy' cannot be used on an already-lazy global");
        return;
    }
    if (!member || !of_type || around->kind == DECL_PROTOCOL || !is_stored(d)) return;
    /* An `override class var` with observers and no initializer overrides the superclass property; it is not stored. */
    if (d->kind == DECL_VAR && (d->mods & MOD_OVERRIDE)) {
        bool has_init = false;
        for (uint32_t i = 0; i < d->as.var_decl.binding_count; i++) has_init |= d->as.var_decl.bindings[i].init != NULL;
        if (!has_init) return;
    }
    /* A wrapper or a macro may turn it into something else. */
    for (uint32_t i = 0; i < d->attrs.count; i++)
        if (!is_built_in(cx, &d->attrs.items[i], scope)) return;
    if (is_generic_place(cx, scope))
        (void)ck_error(cx, ck_word(cx, d, d->mods & MOD_CLASS ? "class" : "static"), "unimplemented_static_var",
                       "static stored properties not supported in generic types or protocol extensions");
    else if (d->mods & MOD_CLASS && (around->kind == DECL_CLASS || around->kind == DECL_ACTOR))
        (void)ck_error(cx, ck_word(cx, d, "class"), "unimplemented_static_var",
                       "class stored properties not supported in classes; did you mean 'static'?");
}

/* ---- Bounds ---- */

/* `T: any P` asks for the box, which nobody inherits. */
static void check_bound(OneCx *cx, const AstType *bound, StrView subject) {
    const AstType *t = dcl_plain_type(bound);
    if (t && t->kind == TYPE_EXISTENTIAL)
        (void)ck_error(cx, t->loc, "requires_conformance_nonprotocol", "type '%.*s' constrained to non-protocol, non-class type 'any'", TEXT(subject));
}

static void check_bounds(OneCx *cx, const AstGenericClause *g, const AstWhereClause *where) {
    for (uint32_t i = 0; i < g->param_count; i++) check_bound(cx, g->params[i].constraint, g->params[i].name.name);
    for (uint32_t i = 0; i < where->req_count; i++) {
        const AstType *subject = where->reqs[i].kind == REQ_CONFORM ? dcl_plain_type(where->reqs[i].lhs) : NULL;
        if (subject && subject->kind == TYPE_NAMED) check_bound(cx, where->reqs[i].rhs, subject->as.named.name.name);
    }
}

/* ---- The walk ---- */

static DsWalk visit_decl(void *ctx, AstDecl **slot, const DsScope *scope) {
    OneCx *cx = ctx;
    const Words w = {cx, NULL};
    const AstDecl *d = *slot;
    switch (d->kind) {
        case DECL_FUNC: case DECL_INIT: case DECL_SUBSCRIPT:
            check_bounds(cx, &d->as.func_decl.generics, &d->as.func_decl.where_clause);
            look_at_params(&w, d->as.func_decl.params, d->as.func_decl.param_count);
            look(&w, d->as.func_decl.ret_type, AT_VALUE);
            break;
        case DECL_VAR: case DECL_LET:
            for (uint32_t i = 0; i < d->as.var_decl.binding_count; i++) look(&w, d->as.var_decl.bindings[i].type, AT_VALUE);
            check_accessors(cx, d);
            check_static(cx, d, scope);
            break;
        case DECL_TYPEALIAS: look(&w, d->as.alias_decl.aliased_type, AT_ALIAS); break;
        case DECL_ENUM_CASE:
            for (uint32_t i = 0; i < d->as.enum_case.elem_count; i++)
                for (uint32_t k = 0; k < d->as.enum_case.elems[i].assoc_count; k++) look(&w, d->as.enum_case.elems[i].assoc_params[k].type, AT_PAYLOAD);
            break;
        case DECL_STRUCT: case DECL_ENUM: case DECL_CLASS: case DECL_ACTOR:
            check_nested(cx, d, scope);
            check_bounds(cx, &d->as.type_decl.generics, &d->as.type_decl.where_clause);
            break;
        case DECL_MACRO: return DS_SKIP;
        default: break;
    }
    return DS_GO;
}

static DsWalk visit_expr(void *ctx, AstExpr **slot, const DsScope *scope) {
    const Words w = {ctx, NULL};
    const AstExpr *e = *slot;
    (void)scope;
    if (e->kind == EXPR_CAST) look(&w, e->as.cast.type, AT_CAST);
    return DS_GO;
}

void ck_places(OneCx *cx, SourceFile *source) {
    const DsVisitor v = {.ctx = cx, .decl = visit_decl, .expr = visit_expr};
    (void)ds_walk_file(&v, source);
}

/* ---- Function words on what is no function ---- */

typedef struct Named { OneCx *cx; const Dcl *from; const DclFile *file; const AstDecl *decl; } Named;

static bool names_param(const AstGenericClause *g, StrView name) {
    for (uint32_t i = 0; i < g->param_count; i++)
        if (sv_eq(g->params[i].name.name, name)) return true;
    return false;
}

typedef enum FuncTarget {
    FT_UNKNOWN = 0,
    FT_UNIT_FUNC,
    FT_NON_UNIT_FUNC,
    FT_OPT_DIRECT,
    FT_OPT_ALIAS,
    FT_NON_FUNC,
} FuncTarget;

/* Classify what `t` resolves to for `@escaping`, `@autoclosure`, `@Sendable`. Follows non-cyclic typealiases. */
static FuncTarget classify_target(const Named *n, const AstType *t, const Dcl *from, const DclFile *file, uint32_t depth) {
    if (depth > 8) return FT_UNKNOWN;
    t = bare(t);
    if (!t) return FT_UNKNOWN;
    switch (t->kind) {
        case TYPE_FUNC: return t->as.func.param_count ? FT_NON_UNIT_FUNC : FT_UNIT_FUNC;
        case TYPE_OPTIONAL: case TYPE_IUO: return depth ? FT_OPT_ALIAS : FT_OPT_DIRECT;
        case TYPE_ARRAY: case TYPE_DICT: case TYPE_TUPLE: case TYPE_INLINE_ARRAY: case TYPE_METATYPE: return FT_NON_FUNC;
        case TYPE_NAMED: {
            if (!depth && !t->as.named.base) {
                const AstDecl *d = n->decl;
                const AstGenericClause *g = d->kind == DECL_TYPEALIAS ? &d->as.alias_decl.generics : is_function(d) ? &d->as.func_decl.generics : NULL;
                if (g && names_param(g, t->as.named.name.name)) return FT_NON_FUNC;
            }
            const Dcl *what = dcl_type_written(n->cx, t, from, file, false);
            if (!what) return FT_UNKNOWN;
            if (dcl_is_type(what) || what->kind == DCL_ASSOC) return FT_NON_FUNC;
            if (what->kind == DCL_TYPEALIAS) {
                if (what->ast && what->ast->as.alias_decl.aliased_type)
                    return classify_target(n, what->ast->as.alias_decl.aliased_type, what->parent ? what->parent : what, dcl_rec(what)->in, depth + 1);
                if (!t->as.named.generic_arg_count) {
                    const Ty *ty = dcl_type(n->cx, what);
                    if (!ty_known(ty)) return FT_UNKNOWN;
                    if (ty_is(ty, TY_FUNC)) return ty->as.func.param_count ? FT_NON_UNIT_FUNC : FT_UNIT_FUNC;
                    if (ty_wrapped(n->cx, ty)) return FT_OPT_ALIAS;
                    if (ty->kind == TY_NOMINAL || ty->kind == TY_TUPLE || ty->kind == TY_METATYPE || ty->kind == TY_EXIST) return FT_NON_FUNC;
                }
            }
            return FT_UNKNOWN;
        }
        default: return FT_UNKNOWN;
    }
}

/* True if `base` in `base.Protocol` is definitely not an existential/protocol type. */
static bool is_non_existential_base(const Named *n, const AstType *base) {
    base = bare(base);
    if (!base) return false;
    switch (base->kind) {
        case TYPE_ARRAY: case TYPE_DICT: case TYPE_OPTIONAL: case TYPE_IUO: case TYPE_TUPLE:
        case TYPE_FUNC: case TYPE_INLINE_ARRAY: case TYPE_METATYPE: case TYPE_OPAQUE:
            return true;
        case TYPE_ANY: case TYPE_EXISTENTIAL: case TYPE_COMPOSITION:
            return false;
        case TYPE_NAMED: {
            if (!base->as.named.base) {
                if (sv_eq_cstr(base->as.named.name.name, "Any") || sv_eq_cstr(base->as.named.name.name, "AnyObject")) return false;
                const AstDecl *d = n->decl;
                const AstGenericClause *g = d->kind == DECL_TYPEALIAS ? &d->as.alias_decl.generics : is_function(d) ? &d->as.func_decl.generics : NULL;
                if (g && names_param(g, base->as.named.name.name)) return true;
            }
            const Dcl *what = dcl_type_written(n->cx, base, n->from, n->file, false);
            if (!what) return false;
            if (what->kind == DCL_PROTOCOL) return false;
            if (dcl_is_type(what) || what->kind == DCL_ASSOC) return true;
            if (what->kind == DCL_TYPEALIAS) {
                const Ty *ty = dcl_type(n->cx, what);
                if (ty_known(ty)) return ty->kind != TY_EXIST && ty->kind != TY_PARAM && ty->kind != TY_ASSOC;
            }
            return false;
        }
        default: return false;
    }
}

/* Check that a typed `throws(T)` clause conforms to `Swift.Error`. */
static void check_thrown_type(const Named *n, const AstType *t) {
    t = bare(t);
    if (!t || !t->loc.line) return;
    const Dcl *err = dcl_known(n->cx, DCL_K_ERROR);
    if (!err) return;
    if (t->kind == TYPE_TUPLE || t->kind == TYPE_FUNC) {
        (void)ck_error(n->cx, t->loc, "thrown_type_not_error", "thrown expression type does not conform to 'Error'");
        return;
    }
    if (t->kind != TYPE_NAMED) return;
    if (!t->as.named.base) {
        const AstDecl *d = n->decl;
        const AstGenericClause *g = d->kind == DECL_TYPEALIAS ? &d->as.alias_decl.generics : is_function(d) ? &d->as.func_decl.generics : NULL;
        if (g && names_param(g, t->as.named.name.name)) return;
    }
    const Dcl *what = dcl_type_written(n->cx, t, n->from, n->file, false);
    if (!what) return;
    const Ty *ty = NULL;
    if (dcl_is_type(what)) {
        AstGenericClause own;
        AstWhereClause where;
        (void)dcl_own_generics(what, &own, &where);
        if (own.param_count || t->as.named.generic_arg_count) return;
        ty = ty_nominal(n->cx, what, NULL, 0);
    } else if (what->kind == DCL_TYPEALIAS && !t->as.named.generic_arg_count) {
        ty = dcl_type(n->cx, what);
        if (!ty_known(ty) || (ty->flags & (TY_HAS_PARAM | TY_HAS_ASSOC))) return;
    } else {
        return;
    }
    const Conf *conf;
    if (ty && ty_known(ty) && ty_conforms(n->cx, ty, err, NULL, &conf) == TY_NO)
        (void)ck_error(n->cx, t->loc, "thrown_type_not_error", "thrown expression type '%s' does not conform to 'Error'", ck_type_text(n->cx, ty));
}

/* True if `t` contains `Self` anywhere (optionally skipping function parameter lists, where contravariant Self is valid). */
static const AstType *find_self_type(const AstType *t, bool skip_func_params) {
    if (!t) return NULL;
    switch (t->kind) {
        case TYPE_SELF: return t;
        case TYPE_OPTIONAL: case TYPE_IUO: case TYPE_ARRAY: case TYPE_OPAQUE: case TYPE_EXISTENTIAL: case TYPE_SUPPRESSED:
        case TYPE_PACK_EXPANSION: case TYPE_PACK_ELEMENT:
            return find_self_type(t->as.unary.inner, skip_func_params);
        case TYPE_ATTRIBUTED: return find_self_type(t->as.attributed.inner, skip_func_params);
        case TYPE_METATYPE: return find_self_type(t->as.metatype.base, skip_func_params);
        case TYPE_DICT: {
            const AstType *k = find_self_type(t->as.dict.key, skip_func_params);
            return k ? k : find_self_type(t->as.dict.value, skip_func_params);
        }
        case TYPE_INLINE_ARRAY: return find_self_type(t->as.inline_array.elem_type, skip_func_params);
        case TYPE_TUPLE:
            for (uint32_t i = 0; i < t->as.tuple.elem_count; i++) {
                const AstType *r = find_self_type(t->as.tuple.elems[i].type, skip_func_params);
                if (r) return r;
            }
            return NULL;
        case TYPE_FUNC:
            if (!skip_func_params) {
                for (uint32_t i = 0; i < t->as.func.param_count; i++) {
                    const AstType *r = find_self_type(t->as.func.params[i], false);
                    if (r) return r;
                }
            }
            return find_self_type(t->as.func.ret_type, skip_func_params);
        case TYPE_NAMED:
            if (t->as.named.base) {
                const AstType *b = find_self_type(t->as.named.base, skip_func_params);
                if (b) return b;
            }
            for (uint32_t i = 0; i < t->as.named.generic_arg_count; i++) {
                const AstType *r = find_self_type(t->as.named.generic_args[i], skip_func_params);
                if (r) return r;
            }
            return NULL;
        default: return NULL;
    }
}

static bool is_top_level_self(const AstType *t) {
    t = bare(t);
    if (!t) return false;
    if (t->kind == TYPE_SELF) return true;
    if (t->kind == TYPE_OPTIONAL || t->kind == TYPE_IUO) return is_top_level_self(t->as.unary.inner);
    return false;
}

static void check_dynamic_self(OneCx *cx, const Dcl *d) {
    const Dcl *owner = d->parent ? dcl_nominal(cx, d) : NULL;
    if (!owner || (owner->kind != DCL_CLASS && owner->kind != DCL_ACTOR)) return;
    const AstDecl *a = d->ast;
    if (is_function(a)) {
        for (uint32_t i = 0; i < a->as.func_decl.param_count; i++) {
            const AstType *hit = find_self_type(a->as.func_decl.params[i].type, true);
            if (hit)
                (void)ck_error(cx, hit->loc, "dynamic_self_invalid",
                               "covariant 'Self' or 'Self?' can only appear as the type of a property, subscript or method result");
        }
        const AstType *ret = a->as.func_decl.ret_type;
        if (ret && !is_top_level_self(ret) && find_self_type(ret, false))
            (void)ck_error(cx, ck_loc(cx, d), "dynamic_self_invalid_method",
                           "covariant 'Self' or 'Self?' can only appear at the top level of method result type");
    } else if (a->kind == DECL_VAR || a->kind == DECL_LET) {
        uint32_t binding = 0;
        const AstPattern *pat = NULL;
        if (!dcl_name_at(a, d->sub, &binding, &pat)) return;
        const AstPatternBinding *b = &a->as.var_decl.bindings[binding];
        if (!b->type || !find_self_type(b->type, false)) return;
        if (is_stored(a)) {
            if (b->init && cx->options->language_mode >= 6)
                (void)ck_error(cx, b->init->loc, "dynamic_self_stored_property_init",
                               "covariant 'Self' type cannot be referenced from a stored property initializer");
            else
                (void)ck_error(cx, ck_loc(cx, d), "dynamic_self_in_stored_property",
                               "stored property cannot have covariant 'Self' type");
        } else if (!is_top_level_self(b->type)) {
            (void)ck_error(cx, ck_loc(cx, d), "dynamic_self_invalid",
                           "covariant 'Self' or 'Self?' can only appear as the type of a property, subscript or method result");
        }
    }
}

static void find_words(const Named *n, const AstType *t) {
    if (!t || !t->loc.line) return;
    const AstAttr *a;
    switch (t->kind) {
        case TYPE_NAMED:
            for (uint32_t i = 0; i < t->as.named.generic_arg_count; i++) find_words(n, t->as.named.generic_args[i]);
            break;
        case TYPE_OPTIONAL: case TYPE_IUO: case TYPE_ARRAY: find_words(n, t->as.unary.inner); break;
        case TYPE_DICT:
            find_words(n, t->as.dict.key);
            find_words(n, t->as.dict.value);
            break;
        case TYPE_TUPLE:
            for (uint32_t i = 0; i < t->as.tuple.elem_count; i++) find_words(n, t->as.tuple.elems[i].type);
            break;
        case TYPE_FUNC:
            for (uint32_t i = 0; i < t->as.func.param_count; i++) find_words(n, t->as.func.params[i]);
            check_thrown_type(n, t->as.func.throws_type);
            find_words(n, t->as.func.ret_type);
            break;
        case TYPE_METATYPE:
            find_words(n, t->as.metatype.base);
            if (t->as.metatype.is_protocol && is_non_existential_base(n, t->as.metatype.base))
                (void)ck_error(n->cx, t->loc, "dot_protocol_on_non_existential",
                               "cannot use '.Protocol' with non-protocol type");
            break;
        case TYPE_ATTRIBUTED: {
            find_words(n, t->as.attributed.inner);
            const FuncTarget ft = classify_target(n, t, n->from, n->file, 0);
            if (ft == FT_NON_UNIT_FUNC) {
                if (bare(t) && bare(t)->kind != TYPE_FUNC && (a = attr_of(t, "@autoclosure")) && ck_stands_at(n->cx, a->loc, a->name))
                    (void)ck_error(n->cx, a->loc, "autoclosure_function_input_nonunit", "argument type of '@autoclosure' parameter must be '()'");
                break;
            }
            if (ft == FT_OPT_ALIAS) {
                if ((a = attr_of(t, "@escaping")) && ck_stands_at(n->cx, a->loc, a->name))
                    (void)ck_error(n->cx, a->loc, "escaping_optional_type_argument", "closure is already escaping in optional type argument");
            }
            if (ft != FT_NON_FUNC && ft != FT_OPT_DIRECT && ft != FT_OPT_ALIAS) break;
            if ((a = attr_of(t, "@autoclosure")) && ck_stands_at(n->cx, a->loc, a->name))
                (void)ck_error(n->cx, a->loc, "autoclosure_function_type", "'@autoclosure' only applies to function types");
            if ((a = attr_of(t, "@Sendable")) && ck_stands_at(n->cx, a->loc, a->name))
                (void)ck_error(n->cx, a->loc, "type_attr_requires_function_type", "'@Sendable' only applies to function types");
            if (ft == FT_NON_FUNC && (a = attr_of(t, "@escaping")) && ck_stands_at(n->cx, a->loc, a->name))
                (void)ck_error(n->cx, a->loc, "type_attr_requires_function_type", "'@escaping' only applies to function types");
            break;
        }
        default: break;
    }
}

/* In a body a local type may have the name: nothing is said there. */
void ck_check_function_words(OneCx *cx, const Dcl *d) {
    const AstDecl *a = d->ast;
    if (!a || !d->parent) return;
    const Named n = {cx, is_function(a) ? d : d->parent, dcl_rec(d)->in, a};
    if (is_function(a)) {
        for (uint32_t i = 0; i < a->as.func_decl.param_count; i++) find_words(&n, a->as.func_decl.params[i].type);
        check_thrown_type(&n, a->as.func_decl.throws_type);
        find_words(&n, a->as.func_decl.ret_type);
    } else if (a->kind == DECL_VAR || a->kind == DECL_LET) {
        for (uint32_t i = 0; i < a->as.var_decl.binding_count; i++) find_words(&n, a->as.var_decl.bindings[i].type);
    } else if (a->kind == DECL_TYPEALIAS) {
        find_words(&n, a->as.alias_decl.aliased_type);
    }
    check_dynamic_self(cx, d);
}
