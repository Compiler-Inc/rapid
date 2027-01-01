/*
 * written_check.c: see written.h. Every rule was measured with the stock compiler, the texts are its own; the programs
 * lie in tests/one/written. Types are walked here and not by the callback of the walk, because what a pack may do
 * depends on the `repeat` around it.
 */
#include "written.h"

#include "dcl_in.h"
#include "expand_internal.h"

#include <string.h>

typedef struct Written {
    OneCx *cx;
    bool ok;
    const AstDecl *extension;            /* the one that `extended` is about */
    const Dcl *extended;                 /* the type it extends, if that is generic; else NULL */
    uint32_t repeats;                    /* `repeat` expressions around the place where the walk is */
} Written;

#define WRONG(w, loc, ...) \
    ((w)->ok = one_refuse((w)->cx, ONE_DECLS, ONE_WHY_SOURCE, ONE_CAP_BASE, (loc), __VA_ARGS__))
#define SV(s) (int)(s).len, (s).ptr

/* The two spellings have different feature gates. When enabled, declaration and body checking in own_decl.c and
 * own_use.c verify the lifetime dependence. */
static void check_lifetimes(Written *w, AstAttrList attrs) {
    for (uint32_t i = 0; i < attrs.count; i++) {
        const AstAttr *a = &attrs.items[i];
        const char *feature;
        if (sv_eq_cstr(a->name, "@_lifetime")) feature = "Lifetimes";
        else if (sv_eq_cstr(a->name, "@lifetime")) feature = "LifetimeDependence";
        else continue;
        if (!one_feature(w->cx->options, feature))
            WRONG(w, a->loc, "'%.*s' attribute is only valid when experimental feature %s is enabled", SV(a->name), feature);
    }
}

static void check_accessors(Written *w, const AstAccessor *items, uint32_t count) {
    for (uint32_t i = 0; i < count; i++) check_lifetimes(w, items[i].attrs);
}

/* The last `sign` between two places of the file that is looked at, where no node of the tree has one; else `from`. */
static SrcLoc place_of(const Written *w, SrcLoc from, uint32_t end, const char *sign) {
    const StrView text = w->cx->module->files[w->cx->file].text;
    const uint32_t len = (uint32_t)strlen(sign);
    SrcLoc at = from, found = from;
    for (; at.offset < end && at.offset + len <= text.len; at.offset++) {
        if (!memcmp(text.ptr + at.offset, sign, len)) {
            found = at;
            found.len = len;
        }
        const bool line = text.ptr[at.offset] == '\n';
        at.line += line;
        at.col = line ? 1 : at.col + 1;
    }
    return found;
}

/* ---- What a name stands for ---- */

typedef enum NameIs { NAME_NO_PARAM = 0, NAME_ONE_TYPE, NAME_PACK, NAME_VALUE } NameIs;

/* The parameters and requirements that a declaration writes itself. */
static const AstGenericClause *own_generics(const AstDecl *d, const AstWhereClause **where) {
    static const AstWhereClause k_none = {0};
    *where = &k_none;
    switch (d->kind) {
        case DECL_STRUCT: case DECL_CLASS: case DECL_ACTOR: case DECL_ENUM: case DECL_EXTENSION:
            *where = &d->as.type_decl.where_clause;
            return d->kind == DECL_EXTENSION ? NULL : &d->as.type_decl.generics;
        case DECL_FUNC: case DECL_INIT: case DECL_SUBSCRIPT:
            *where = &d->as.func_decl.where_clause;
            return &d->as.func_decl.generics;
        case DECL_TYPEALIAS:
            *where = &d->as.alias_decl.where_clause;
            return &d->as.alias_decl.generics;
        case DECL_MACRO:
            *where = &d->as.macro_decl.where_clause;
            return &d->as.macro_decl.generics;
        default: return NULL;
    }
}

static NameIs param_named(const AstGenericClause *g, StrView name) {
    for (uint32_t i = 0; g && i < g->param_count; i++) {
        const AstGenericParam *p = &g->params[i];
        if (sv_eq(p->name.name, name)) return p->is_pack ? NAME_PACK : p->is_value ? NAME_VALUE : NAME_ONE_TYPE;
    }
    return NAME_NO_PARAM;
}

/* The type that an extension extends, if a name in it can mean a parameter of it. */
static const Dcl *extended_generic(Written *w, const AstDecl *extension) {
    if (w->extension == extension) return w->extended;
    w->extension = extension;
    w->extended = NULL;
    const Dcl *ext = dcl_of_ast(w->cx, extension, 0);
    const Dcl *type = ext ? dcl_nominal(w->cx, ext) : NULL;
    const GenSig *sig = NULL;
    if (!type || !dcl_sig(w->cx, type, &sig) || !sig) return NULL;
    return w->extended = type;
}

static NameIs name_in_extension(Written *w, const AstDecl *extension, StrView name) {
    for (const Dcl *d = extended_generic(w, extension); d && d->kind != DCL_MODULE; d = d->parent) {
        uint32_t depth, index;
        bool is_pack = false;
        const GenSig *sig = NULL;
        if (d->kind == DCL_EXTENSION && !(d = dcl_nominal(w->cx, d))) break;
        if (!dcl_generic_index(w->cx, d, name, &depth, &index, &is_pack)) continue;
        if (is_pack) return NAME_PACK;
        const uint32_t flat = dcl_sig(w->cx, d, &sig) && sig ? dcl_sig_param(sig, depth, index) : UINT32_MAX;
        return flat != UINT32_MAX && sig->params[flat].is_value ? NAME_VALUE : NAME_ONE_TYPE;
    }
    return NAME_NO_PARAM;
}

static NameIs what_is(Written *w, const AstDecl *own, const DsScope *scope, StrView name) {
    const AstWhereClause *where;
    NameIs is = !own ? NAME_NO_PARAM : own->kind == DECL_EXTENSION ? name_in_extension(w, own, name) : param_named(own_generics(own, &where), name);
    for (; !is && scope; scope = scope->parent) {
        const AstDecl *d = scope->decl;
        if (!d) continue;
        is = d->kind == DECL_EXTENSION ? name_in_extension(w, d, name) : param_named(own_generics(d, &where), name);
    }
    return is;
}

/* ---- Types ---- */

/* Where a type stands. */
typedef enum Place {
    PLACE_SOLE = 0,                      /* the type of one thing */
    PLACE_LIST,                          /* a parameter or a tuple element: there may be several, or none */
    PLACE_ARGUMENT,                      /* between `<` and `>`, or a side of `==` */
    PLACE_OPEN                           /* not told by the walk, or looked at elsewhere */
} Place;

typedef struct Around {
    const AstDecl *own;                  /* the declaration whose clauses are looked at, when the walk is not in it yet */
    const DsScope *scope;
    Place place;
    bool in_repeat;
    bool of_each;                        /* the type that an `each` stands in front of */
    bool *refers;                        /* set by a pack inside the innermost `repeat` */
} Around;

static void check_type(Written *w, const AstType *t, Around at);

static void check_inner(Written *w, const AstType *t, Around at, Place place) {
    at.of_each = false;
    at.place = place;
    check_type(w, t, at);
}

static void check_types(Written *w, AstType *const *types, uint32_t count, Around at, Place place) {
    for (uint32_t i = 0; i < count; i++) check_inner(w, types[i], at, place);
}

static bool is_placeholder(const AstType *t) { return t->kind == TYPE_ERROR || (t->kind == TYPE_NAMED && sv_eq_cstr(t->as.named.name.name, "_")); }

/* The parser gives a number as a name that begins like one. */
static bool is_value_argument(Written *w, const AstType *t, Around at) {
    if (t->kind != TYPE_NAMED || t->as.named.base || !t->as.named.name.name.len) return false;
    const char c = t->as.named.name.name.ptr[0];
    return c == '-' || (c >= '0' && c <= '9') || what_is(w, at.own, at.scope, t->as.named.name.name) == NAME_VALUE;
}

/* `S<3>`, `S<N>` and `S<Int>` against what the parameters of S are. An alias has parameters of its own. */
static void check_arguments(Written *w, const AstType *t, Around at) {
    const uint32_t count = t->as.named.generic_arg_count;
    if (!count) return;
    const Dcl *d = dcl_nominal_named(w->cx, t, one_walk_scope(w->cx, at.scope), dcl_file_of(w->cx, w->cx->file));
    const GenSig *sig = NULL;
    if (!d || !dcl_is_type(d) || !sv_eq(d->name, t->as.named.name.name) || !dcl_sig(w->cx, d, &sig) || !sig) return;
    const uint32_t own = sig->depth_counts[sig->depth_count - 1], first = sig->param_count - own;
    bool variadic = false;
    for (uint32_t i = 0; i < own; i++) variadic |= sig->params[first + i].is_pack;
    for (uint32_t i = 0; i < count; i++) {
        const AstType *arg = t->as.named.generic_args[i];
        if (arg->kind == TYPE_PACK_EXPANSION && !variadic) {
            WRONG(w, arg->loc, "pack expansion can only appear in a function parameter list, tuple element, or generic "
                               "argument of a variadic type");
        }
        if (variadic || count != own) continue;
        const bool value = is_value_argument(w, arg, at);
        if (value && !sig->params[first + i].is_value) {
            WRONG(w, t->loc, "cannot use value type '%.*s' for generic argument %u of '%.*s'", SV(arg->as.named.name.name),
                  i + 1, SV(d->name));
        }
        if (!value && sig->params[first + i].is_value && !is_placeholder(arg)) {
            const bool found = arg->kind != TYPE_NAMED || what_is(w, at.own, at.scope, arg->as.named.name.name) ||
                               dcl_nominal_named(w->cx, arg, one_walk_scope(w->cx, at.scope), dcl_file_of(w->cx, w->cx->file));
            WRONG(w, found ? t->loc : arg->loc, "cannot pass a type as a value for generic value %u of '%.*s'", i + 1, SV(d->name));
        }
    }
}

/* `each T.Type` and `each T.Element` are `each` of something that is no pack. The tree has no parentheses: in
 * `(each T).Type` one follows T. */
static void check_base(Written *w, const AstType *base, Around at, Place place) {
    const AstType *of = base->kind == TYPE_PACK_ELEMENT ? base->as.unary.inner : NULL;
    if (of && of->kind == TYPE_NAMED) {
        const StrView text = w->cx->module->files[w->cx->file].text, name = of->as.named.name.name;
        uint32_t end = of->loc.offset + name.len;
        const bool here = end <= text.len && !memcmp(text.ptr + of->loc.offset, name.ptr, name.len);     /* not from a macro */
        while (here && end < text.len && strchr(" \t\r\n", text.ptr[end])) end++;
        if (here && end < text.len && text.ptr[end] == '.') WRONG(w, base->loc, "'each' cannot be applied to a non-pack type");
    }
    check_inner(w, base, at, place);
}

/* Imported signatures have already been checked. For source, admit only types whose layout,
 * ownership and symbol spelling are known here. Other Builtin types can have parameters or their own ownership rules. */
static bool check_builtin(Written *w, const AstType *t, Around at) {
    const AstType *base = t->as.named.base ? t->as.named.base : t;
    if (base->kind != TYPE_NAMED || base->as.named.base || !sv_eq_cstr(base->as.named.name.name, "Builtin") ||
        what_is(w, at.own, at.scope, base->as.named.name.name)) return false;
    const Dcl *scope = one_walk_scope(w->cx, at.scope);
    const DclFile *file = dcl_file_of(w->cx, w->cx->file);
    const DclBuiltin b = dcl_builtin_base(w->cx, base, scope, file, false);
    if (b == DCL_NOT_BUILTIN || b == DCL_BUILTIN_LIBRARY) return false;
    if (b == DCL_BUILTIN_MISSING || base == t) {
        WRONG(w, base->loc, "cannot find type 'Builtin' in scope");
        return true;
    }
    if (base->as.named.generic_arg_count) {
        WRONG(w, base->loc, "cannot specialize non-generic type 'module<Builtin>'");
        return true;
    }
    const StrView name = t->as.named.name.name;
    static const char *const known[] = {
        "Int1", "Int8", "Int16", "Int32", "Int64", "Int128", "Word", "RawPointer",
        "FPIEEE16", "FPIEEE32", "FPIEEE64",
        "NativeObject", "BridgeObject", "UnsafeValueBuffer", "AnyObject",
        "Executor", "Job", "RawUnsafeContinuation",
    };
    for (size_t i = 0; i < sizeof known / sizeof *known; i++) {
        if (!sv_eq_cstr(name, known[i])) continue;
        if (t->as.named.generic_arg_count) WRONG(w, t->loc, "cannot specialize non-generic type 'Builtin.%.*s'", SV(name));
        return true;
    }
    w->ok = one_refuse(w->cx, ONE_DECLS, ONE_WHY_UNSUPPORTED, ONE_CAP_BASE, t->loc,
                       "the source type 'Builtin.%.*s' is not supported yet", SV(name));
    return true;
}

static void check_name(Written *w, const AstType *t, Around at) {
    const StrView name = t->as.named.name.name;
    if (check_builtin(w, t, at)) return;
    if (t->as.named.base) check_base(w, t->as.named.base, at, PLACE_OPEN);
    check_types(w, t->as.named.generic_args, t->as.named.generic_arg_count, at, PLACE_ARGUMENT);
    check_arguments(w, t, at);
    if (t->as.named.base) return;
    const NameIs is = what_is(w, at.own, at.scope, name);
    if (is == NAME_PACK && !at.in_repeat) WRONG(w, t->loc, "pack reference '%.*s' requires expansion using keyword 'repeat'", SV(name));
    else if (is == NAME_PACK && !at.of_each) WRONG(w, t->loc, "type pack '%.*s' must be referenced with 'each'", SV(name));
    if (is == NAME_VALUE && at.place < PLACE_ARGUMENT) WRONG(w, t->loc, "using value generic '%.*s' here is not allowed", SV(name));
}

static void check_each(Written *w, const AstType *t, Around at) {
    const AstType *of = t->as.unary.inner;
    if (at.refers) *at.refers = true;
    if (of->kind == TYPE_ERROR) return;
    if (of->kind != TYPE_NAMED || of->as.named.base) {               /* `each T.Element` is `each (T.Element)` */
        WRONG(w, t->loc, "'each' cannot be applied to a non-pack type");
    } else if (what_is(w, at.own, at.scope, of->as.named.name.name) != NAME_PACK) {
        WRONG(w, t->loc, "'each' cannot be applied to non-pack type '%.*s'", SV(of->as.named.name.name));
    } else {
        at.of_each = true;
        at.place = PLACE_OPEN;
        check_type(w, of, at);
    }
}

static void check_repeat(Written *w, const AstType *t, Around at) {
    bool refers = false;
    const bool before = w->ok;
    if (at.place == PLACE_SOLE) {
        WRONG(w, t->loc, "pack expansion can only appear in a function parameter list, tuple element, or generic argument "
                         "of a variadic type");
        return;
    }
    w->ok = true;
    check_type(w, t->as.unary.inner, (Around){.own = at.own, .scope = at.scope, .in_repeat = true, .refers = &refers});
    if (!refers && w->ok) WRONG(w, t->loc, "pack expansion must contain at least one pack reference");
    if (refers && at.refers) *at.refers = true;
    w->ok &= before;
}

static void check_type(Written *w, const AstType *t, Around at) {
    if (!t) return;
    switch (t->kind) {
        case TYPE_ERROR: case TYPE_SELF: case TYPE_ANY: return;
        case TYPE_NAMED: check_name(w, t, at); return;
        case TYPE_PACK_ELEMENT: check_each(w, t, at); return;
        case TYPE_PACK_EXPANSION: check_repeat(w, t, at); return;
        case TYPE_OPTIONAL: case TYPE_IUO: case TYPE_ARRAY: case TYPE_OPAQUE: case TYPE_EXISTENTIAL: case TYPE_SUPPRESSED:
            check_inner(w, t->as.unary.inner, at, PLACE_SOLE);
            return;
        case TYPE_DICT:
            check_inner(w, t->as.dict.key, at, PLACE_SOLE);
            check_inner(w, t->as.dict.value, at, PLACE_SOLE);
            return;
        case TYPE_INLINE_ARRAY: check_inner(w, t->as.inline_array.elem_type, at, PLACE_SOLE); return;
        case TYPE_TUPLE:                 /* `(T)` is no tuple but T */
            for (uint32_t i = 0; i < t->as.tuple.elem_count; i++) check_inner(w, t->as.tuple.elems[i].type, at, PLACE_LIST);
            return;
        case TYPE_FUNC:
            check_types(w, t->as.func.params, t->as.func.param_count, at, PLACE_LIST);
            check_inner(w, t->as.func.throws_type, at, PLACE_SOLE);
            check_inner(w, t->as.func.ret_type, at, PLACE_SOLE);
            return;
        case TYPE_COMPOSITION: check_types(w, t->as.comp.types, t->as.comp.type_count, at, PLACE_SOLE); return;
        case TYPE_ATTRIBUTED:
            check_lifetimes(w, t->as.attributed.attrs);
            check_type(w, t->as.attributed.inner, at);
            return;
        case TYPE_METATYPE: check_base(w, t->as.metatype.base, at, PLACE_SOLE); return;
    }
}

/* ---- Generic clauses ---- */

/* `repeat` in front of a requirement is about both sides. */
static void check_requirement(Written *w, const AstGenericReq *r, Around at) {
    const bool repeated = r->lhs && r->lhs->kind == TYPE_PACK_EXPANSION;
    if (r->lhs && r->rhs && r->lhs->kind == TYPE_NAMED && !r->lhs->as.named.base) {
        const StrView name = r->lhs->as.named.name.name;
        const NameIs is = what_is(w, at.own, at.scope, name);
        const bool same = r->kind == REQ_SAME_TYPE, value = same && is_value_argument(w, r->rhs, at);
        const SrcLoc sign = is == NAME_NO_PARAM ? r->lhs->loc : place_of(w, r->lhs->loc, r->rhs->loc.offset, same ? "==" : ":");
        if (is == NAME_VALUE && !same) WRONG(w, sign, "cannot use type constraint with generic value parameter '%.*s'", SV(name));
        if (is == NAME_VALUE && same && !value) WRONG(w, sign, "cannot constrain value parameter '%.*s' to be a type", SV(name));
        if (is == NAME_ONE_TYPE && value) {
            WRONG(w, sign, "cannot constrain type parameter '%.*s' to be integer '%.*s'", SV(name), SV(r->rhs->as.named.name.name));
        }
    }
    check_inner(w, r->lhs, at, PLACE_ARGUMENT);
    at.in_repeat = repeated;
    check_inner(w, r->rhs, at, PLACE_ARGUMENT);
}

/* `T: Int` and `let N: UInt8`. */
static void check_constraint(Written *w, const AstGenericParam *p, const DsScope *scope) {
    if (!p->constraint || p->constraint->kind != TYPE_NAMED) return;
    const Dcl *d = dcl_nominal_named(w->cx, p->constraint, one_walk_scope(w->cx, scope), dcl_file_of(w->cx, w->cx->file));
    if (!d) return;
    if (p->is_value && d != dcl_find_type(w->cx, "Swift", "Int")) {
        WRONG(w, p->constraint->loc, "'%.*s' is not a supported value type for '%.*s'", SV(d->name), SV(p->name.name));
    }
    if (!p->is_value && !p->is_suppressed && (d->kind == DCL_STRUCT || d->kind == DCL_ENUM)) {
        WRONG(w, p->constraint->loc, "type '%.*s' constrained to non-protocol, non-class type '%.*s'", SV(p->name.name), SV(d->name));
    }
}

static void check_clauses(Written *w, const AstDecl *d, const DsScope *scope) {
    const AstWhereClause *where;
    const AstGenericClause *g = own_generics(d, &where);
    const Around at = {.own = d, .scope = scope};
    for (uint32_t i = 0; g && i < g->param_count; i++) {
        Around in_constraint = at;
        check_lifetimes(w, g->params[i].attrs);
        in_constraint.in_repeat = g->params[i].is_pack;
        check_inner(w, g->params[i].constraint, in_constraint, PLACE_OPEN);
        check_constraint(w, &g->params[i], scope);
        if (g->params[i].is_value && !g->params[i].constraint) {
            WRONG(w, g->params[i].name.loc, "value generic '%.*s' must have an explicit value type declared",
                  SV(g->params[i].name.name));
        }
    }
    for (uint32_t i = 0; i < where->req_count; i++) check_requirement(w, &where->reqs[i], at);
}

/* Only a call can tell where one pack ends and the next begins, by its labels; a type has none. */
static void check_pack_count(Written *w, const AstDecl *d) {
    const AstWhereClause *where;
    const AstGenericClause *g = own_generics(d, &where);
    if (!g || d->kind == DECL_FUNC || d->kind == DECL_INIT || d->kind == DECL_SUBSCRIPT || d->kind == DECL_MACRO) return;
    uint32_t packs = 0;
    SrcLoc last = d->loc;
    for (uint32_t i = 0; i < g->param_count; i++) {
        if (g->params[i].is_pack && packs++ == 1) last = g->params[i].name.loc;
    }
    if (packs && d->kind == DECL_ENUM) WRONG(w, d->as.type_decl.name.loc, "enums cannot declare a type pack");
    if (packs > 1) WRONG(w, last, "generic type cannot declare more than one type pack");
}

/* ---- Declarations with parameters ---- */

static void check_params(Written *w, const AstDecl *d, const AstParam *params, uint32_t count, const DsScope *scope) {
    const Around at = {.own = d, .scope = scope};
    for (uint32_t i = 0; i < count; i++) {
        const AstType *t = params[i].type;
        check_lifetimes(w, params[i].attrs);
        if (t) check_inner(w, t, at, PLACE_LIST);
        const bool many = params[i].is_variadic || (t && t->kind == TYPE_PACK_EXPANSION);
        const StrView label = i + 1 < count ? params[i + 1].label : sv_empty();
        /* Without a label of its own the name is one, except in a subscript. */
        const bool named = label.len ? !sv_eq_cstr(label, "_") : d->kind != DECL_SUBSCRIPT;
        if (many && i + 1 < count && !named) {
            WRONG(w, params[i + 1].name.loc, "a parameter following a variadic parameter requires a label");
        }
    }
}

/* What is wrong only because it is the type of a variable; the walk comes to the rest of it. */
static void check_annotation(Written *w, const AstType *t, const DsScope *scope) {
    if (!t) return;
    if (t->kind == TYPE_PACK_EXPANSION || (t->kind == TYPE_NAMED && !t->as.named.base && !t->as.named.generic_arg_count &&
                                           what_is(w, NULL, scope, t->as.named.name.name) == NAME_VALUE)) {
        check_type(w, t, (Around){.scope = scope});
    }
}

/* ---- Macro declarations ---- */

/* The word behind the parenthesis of `@attached(member, names: named(x))`. */
static StrView role_of(const AstAttr *a) {
    uint32_t from = 0, to;
    const StrView s = a->raw_args;
    while (from < s.len && (s.ptr[from] == '(' || s.ptr[from] == ' ' || s.ptr[from] == '\t' || s.ptr[from] == '\n')) from++;
    for (to = from; to < s.len && ((s.ptr[to] >= 'a' && s.ptr[to] <= 'z') || (s.ptr[to] >= 'A' && s.ptr[to] <= 'Z')); to++) {}
    return sv_make(s.ptr + from, to - from);
}

typedef struct Roles {
    uint32_t freestanding, attached;
    bool expression;
} Roles;

static Roles check_roles(Written *w, const AstDecl *d) {
    Roles roles = {0};
    for (uint32_t i = 0; i < d->attrs.count; i++) {
        const AstAttr *a = &d->attrs.items[i];
        const bool freestanding = sv_eq_cstr(a->name, "@freestanding");
        if (!freestanding && !sv_eq_cstr(a->name, "@attached")) continue;
        const StrView role = role_of(a);
        roles.freestanding += freestanding;
        roles.attached += !freestanding;
        roles.expression |= sv_eq_cstr(role, "expression");
        if (!sv_eq_cstr(role, "codeItem") && !sv_eq_cstr(role, "preamble")) continue;
        WRONG(w, place_of(w, a->loc, d->as.macro_decl.name.loc.offset, sv_eq_cstr(role, "preamble") ? "preamble" : "codeItem"),
              "%.*s macros are an experimental feature that is not enabled", SV(role));
    }
    return roles;
}

static bool is_external(const AstExpr *e) { return sv_eq_cstr(e->as.pound.name, "#externalMacro"); }

static void check_macro(Written *w, const AstDecl *d, const DsScope *scope) {
    const AstIdent *name = &d->as.macro_decl.name;
    const AstExpr *init = d->as.macro_decl.init;
    const AstType *result = d->as.macro_decl.ret_type;
    const Roles roles = check_roles(w, d);
    if (scope) WRONG(w, name->loc, "macro '%.*s' can only be declared at file scope", SV(name->name));
    if (!roles.freestanding && !roles.attached) {
        WRONG(w, name->loc, "macro '%.*s' must declare its applicable roles via '@freestanding' or '@attached'", SV(name->name));
    }
    if (roles.freestanding > 1) WRONG(w, name->loc, "macro can only have a single freestanding role");
    if (result && !roles.expression) {
        const Ty *t = dcl_resolve(w->cx, result, dcl_this_module(w->cx));
        if (ty_known(t) && !ty_is_void(t)) {
            WRONG(w, place_of(w, name->loc, result->loc.offset, "->"), "only a freestanding expression macro can produce a result");
        }
    }
    if (!init) {
        WRONG(w, name->loc, "macro '%.*s' requires a definition", SV(name->name));
    } else if (init->kind != EXPR_POUND_EXPR) {
        WRONG(w, init->loc, "macro must itself be defined by a macro expansion expression (starting with '#')");
    } else if (is_external(init)) {
        const Dcl *macro = dcl_of_ast(w->cx, d, 0);
        if (macro && !dcl_macro_impl(w->cx, macro)) {
            WRONG(w, init->loc, "arguments to `#externalMacro` must be string literals naming the external macro's module and type");
        }
    }
}

/* ---- The walk ---- */

static bool within(AstType *const *slot, const void *items, size_t size) {
    const char *at = (const char *)slot, *from = items;
    return from && at >= from && at < from + size;
}

/* Those are looked at by check_decl, which knows what they belong to. */
static bool looked_at(AstType *const *slot, const AstDecl *d) {
    const AstWhereClause *where;
    const AstGenericClause *g = own_generics(d, &where);
    if (within(slot, where->reqs, where->req_count * sizeof(*where->reqs))) return true;
    if (g && within(slot, g->params, g->param_count * sizeof(*g->params))) return true;
    if (d->kind != DECL_FUNC && d->kind != DECL_INIT && d->kind != DECL_SUBSCRIPT) return false;
    return slot == &d->as.func_decl.ret_type ||
           within(slot, d->as.func_decl.params, d->as.func_decl.param_count * sizeof(*d->as.func_decl.params));
}

static DsWalk check_decl(void *ctx, AstDecl **slot, const DsScope *scope) {
    Written *w = ctx;
    const AstDecl *d = *slot;
    const Around at = {.own = d, .scope = scope};
    if (one_is_unparsed_branch(d)) return DS_SKIP;
    check_lifetimes(w, d->attrs);
    check_pack_count(w, d);
    check_clauses(w, d, scope);
    switch (d->kind) {
        case DECL_FUNC: case DECL_INIT: case DECL_SUBSCRIPT:
            check_params(w, d, d->as.func_decl.params, d->as.func_decl.param_count, scope);
            check_accessors(w, d->as.func_decl.accessors, d->as.func_decl.accessor_count);
            for (uint32_t i = 0; i < d->as.func_decl.ret_generics.param_count; i++)
                check_lifetimes(w, d->as.func_decl.ret_generics.params[i].attrs);
            check_type(w, d->as.func_decl.ret_type, at);
            return DS_GO;
        case DECL_VAR: case DECL_LET:
            for (uint32_t i = 0; i < d->as.var_decl.binding_count; i++) {
                const AstPatternBinding *b = &d->as.var_decl.bindings[i];
                check_accessors(w, b->accessors, b->accessor_count);
                check_annotation(w, b->type, scope);
            }
            return DS_GO;
        case DECL_ENUM_CASE:
            for (uint32_t i = 0; i < d->as.enum_case.elem_count; i++) {
                const AstEnumCaseElem *e = &d->as.enum_case.elems[i];
                for (uint32_t k = 0; k < e->assoc_count; k++) check_lifetimes(w, e->assoc_params[k].attrs);
            }
            return DS_GO;
        case DECL_TYPEALIAS:
            check_type(w, d->as.alias_decl.aliased_type, at);
            return DS_SKIP;
        case DECL_MACRO:
            check_macro(w, d, scope);
            check_params(w, d, d->as.macro_decl.params, d->as.macro_decl.param_count, scope);
            check_type(w, d->as.macro_decl.ret_type, at);
            return DS_SKIP;
        default: return DS_GO;
    }
}

static DsWalk check_written(void *ctx, AstType **slot, const DsScope *scope) {
    if (scope && scope->decl && looked_at(slot, scope->decl)) return DS_SKIP;
    const Written *w = ctx;
    check_type(ctx, *slot, (Around){.scope = scope, .place = PLACE_OPEN, .in_repeat = w->repeats > 0});
    return DS_SKIP;
}

/* `repeat f(MemoryLayout<each T>.size)`: the types in what is repeated may name a pack. */
static DsWalk enter_expr(void *ctx, AstExpr **slot, const DsScope *scope) {
    Written *w = ctx;
    (void)scope;
    const AstExpr *e = *slot;
    w->repeats += e->kind == EXPR_REPEAT;
    if (e->kind == EXPR_CLOSURE) {
        check_lifetimes(w, e->as.closure.attrs);
        for (uint32_t i = 0; i < e->as.closure.param_count; i++) check_lifetimes(w, e->as.closure.params[i].attrs);
    }
    return DS_GO;
}

static void leave_expr(void *ctx, AstExpr **slot, const DsScope *scope) {
    Written *w = ctx;
    (void)scope;
    w->repeats -= (*slot)->kind == EXPR_REPEAT;
}

bool one_check_written(OneCx *cx, SourceFile *file) {
    Written w = {.cx = cx, .ok = true};
    ds_walk_file(&(DsVisitor){.ctx = &w, .decl = check_decl, .expr = enter_expr, .type = check_written,
                              .leave_expr = leave_expr}, file);
    return w.ok;
}
