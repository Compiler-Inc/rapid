/* ck_types.c: what types say about themselves: superclasses, protocols, raw types, and the members that each kind of type may
 * have. */
#include "ck.h"
#include "dcl_in.h"
#include "dcl_lists.h"

#include <string.h>

#define NAME(d) (int)(d)->name.len, (d)->name.ptr

static bool in_module(const Dcl *d) { return d->file != UINT32_MAX && !dcl_from_image(d); }
static bool is_class(const Dcl *d) { return d->kind == DCL_CLASS || d->kind == DCL_ACTOR; }

/* What the name in an inheritance clause means, aliases followed. NULL: not known, or no name. */
static const Dcl *inherited(OneCx *cx, const Dcl *d, const AstType *t) {
    t = dcl_plain_type(t);
    if (!t || t->kind != TYPE_NAMED) return NULL;
    return dcl_inherited(cx, t, d);
}

/* ---- Superclasses ---- */

/* The class that stands in the clause of `d`, whether it may stand there or not. */
static const Dcl *written_superclass(OneCx *cx, const Dcl *d) {
    if (!in_module(d) || !d->ast) return NULL;
    for (uint32_t i = 0; i < d->ast->as.type_decl.inherit_count; i++) {
        const Dcl *c = inherited(cx, d, d->ast->as.type_decl.inherits[i]);
        if (c && c->kind == DCL_CLASS) return c;
    }
    return NULL;
}

/* Stock names one class of a circle, the first it comes to. */
static bool is_circular(OneCx *cx, const Dcl *d) {
    const Dcl *slow = d, *fast = d, *first = d;
    do {
        slow = written_superclass(cx, slow);
        fast = written_superclass(cx, fast);
        if (fast) fast = written_superclass(cx, fast);
    } while (slow && fast && slow != fast);
    if (!slow || !fast) return false;
    bool in_circle = false;
    const Dcl *c = slow;
    do {
        in_circle |= c == d;
        if (c->file < first->file || (c->file == first->file && c->loc.offset < first->loc.offset)) first = c;
        c = written_superclass(cx, c);
    } while (c != slow);
    if (in_circle && first == d) (void)ck_error(cx, ck_loc(cx, d), "circular_class_inheritance", "'%.*s' inherits from itself", NAME(d));
    return true;
}

static void check_superclass(OneCx *cx, const Dcl *d, const Dcl *c, const Dcl **before, uint32_t at, SrcLoc loc) {
    if (d->kind == DCL_ACTOR || c->kind == DCL_ACTOR) {
        (void)ck_error(cx, loc, "actor_inheritance", "actor types do not support inheritance");
        return;
    }
    if (*before) {
        (void)ck_error(cx, loc, "multiple_inheritance", "multiple inheritance from classes '%.*s' and '%.*s'", NAME(*before), NAME(c));
        return;
    }
    *before = c;
    if (!at) ck_check_super_alias(cx, dcl_plain_type(d->ast->as.type_decl.inherits[0]), d);
    if (at) (void)ck_error(cx, loc, "superclass_not_first", "superclass '%.*s' must appear first in the inheritance clause", NAME(c));
    else if (in_module(c) && c->flags & DCL_F_FINAL)
        (void)ck_error(cx, ck_loc(cx, d), "inheritance_from_final_class", "inheritance from a final class '%.*s'", NAME(c));
}

/* ---- The clause ---- */

static void check_clause(OneCx *cx, const Dcl *d, const Dcl *type) {
    const AstDecl *a = d->ast;
    const Dcl *superclass = NULL, *raw = NULL;
    if (d->kind == DCL_EXTENSION && type->kind == DCL_PROTOCOL) {
        if (a->as.type_decl.inherit_count)
            (void)ck_error(cx, ck_loc(cx, d), "extension_protocol_inheritance", "extension of protocol '%.*s' cannot declare inheritance relationship", NAME(type));
        return;
    }
    for (uint32_t i = 0; i < a->as.type_decl.inherit_count; i++) {
        const AstType *t = a->as.type_decl.inherits[i];
        const AstType *plain = dcl_plain_type(t);
        const Dcl *p = inherited(cx, d, t);
        const SrcLoc loc = plain->loc;
        if (!p) {
            if (cx->options->warnings_as_errors && !cx->options->suppress_warnings &&
                ast_legacy_class_constraint(a, plain))
                (void)ck_error(cx, loc, "class_constraint_deprecated",
                               "the 'class' constraint is deprecated, use 'AnyObject' instead");
            if (plain && plain->kind == TYPE_NAMED && !plain->as.named.base &&
                sv_eq_cstr(plain->as.named.name.name, "AnyObject") &&
                (type->kind == DCL_STRUCT || type->kind == DCL_ENUM)) {
                (void)ck_error(cx, loc, "inheritance_from_anyobject",
                               "non-class type '%.*s' cannot conform to 'AnyObject'", NAME(type));
            }
            continue;
        }
        if (p->kind == DCL_PROTOCOL) {
            DclList family;
            bool class_bound = false;
            if ((type->kind == DCL_STRUCT || type->kind == DCL_ENUM) && dcl_proto_family(cx, p, &family, &class_bound) && class_bound)
                (void)ck_error(cx, ck_loc(cx, d), "non_class_cannot_conform_to_class_protocol",
                               "non-class type '%.*s' cannot conform to class protocol '%.*s'", NAME(type), NAME(p));
        } else if (is_class(p) && is_class(d)) {
            check_superclass(cx, d, p, &superclass, i, loc);
        } else if (p->kind == DCL_CLASS && (d->kind == DCL_PROTOCOL || d->kind == DCL_ASSOC)) {
            continue;                                                        /* only its subclasses conform */
        } else if (d->kind == DCL_ASSOC) {
            (void)ck_error(cx, loc, "requires_conformance_nonprotocol", "type 'Self.%.*s' constrained to non-protocol, non-class type '%.*s'", NAME(d), NAME(p));
        } else if (d->kind == DCL_ENUM) {
            if (raw) (void)ck_error(cx, loc, "multiple_enum_raw_types", "multiple enum raw types '%.*s' and '%.*s'", NAME(raw), NAME(p));
            else if (i) (void)ck_error(cx, loc, "raw_type_not_first", "raw type '%.*s' must appear first in the enum inheritance clause", NAME(p));
            if (!raw && !i) ck_check_raw_type(cx, type, p, loc);
            raw = p;
        } else if (dcl_is_type(p)) {
            /* A class, an actor and a protocol could have named a class there. */
            if (is_class(d) || d->kind == DCL_PROTOCOL)
                (void)ck_error(cx, loc, "inheritance_from_non_protocol_or_class", "inheritance from non-protocol, non-class type '%.*s'", NAME(p));
            else
                (void)ck_error(cx, loc, "inheritance_from_non_protocol", "inheritance from non-protocol type '%.*s'", NAME(p));
        }
    }
}

/* ---- Conformances that are stated twice ---- */

typedef struct Stated { const Dcl *proto, *where; SrcLoc loc; const Dcl *by; } Stated;
typedef ONE_VEC(Stated) StatedList;

static void add_stated(OneCx *cx, StatedList *to, const Dcl *where, const Dcl *by) {
    if (!where->ast || !in_module(where)) return;
    for (uint32_t i = 0; i < where->ast->as.type_decl.inherit_count; i++) {
        const AstType *t = where->ast->as.type_decl.inherits[i];
        const Dcl *p = inherited(cx, where, t);
        /* Marker protocols can be said again. */
        if (p && p->kind == DCL_PROTOCOL && !(p->flags & DCL_F_MARKER)) *ONE_PUSH(cx->scratch, to) = (Stated){p, where, dcl_plain_type(t)->loc, by};
    }
}

static bool comes_before(const Stated *a, const Stated *b) {
    if (a->where == b->where) return a->loc.offset < b->loc.offset;
    if (a->where->kind != DCL_EXTENSION) return true;
    if (b->where->kind != DCL_EXTENSION) return false;
    return a->where->file == b->where->file ? a->loc.offset < b->loc.offset : a->where->file < b->where->file;
}

static void check_stated(OneCx *cx, const Dcl *type) {
    const DclBody *b = dcl_rec(type)->body;
    if (!b || type->kind == DCL_PROTOCOL) return;
    StatedList all = {0};
    add_stated(cx, &all, type, type);
    for (uint32_t i = 0; i < b->extensions.count; i++) add_stated(cx, &all, b->extensions.items[i], type);
    const uint32_t own = all.count;
    if (!own) return;
    /* With all that those inherit. */
    const Dcl *super = is_class(type) && !is_circular(cx, type) ? written_superclass(cx, type) : NULL;
    DclList above;
    if (super && dl_is_rooted(cx, super) && dl_all_protocols(cx, super, &above))
        for (uint32_t i = 0; i < above.count; i++)
            if (!(above.items[i]->flags & DCL_F_MARKER)) *ONE_PUSH(cx->scratch, &all) = (Stated){above.items[i], super, super->loc, super};
    for (uint32_t i = 0; i < own; i++) {
        const Stated *s = &all.items[i];
        if (s->where->file != cx->file || !ck_is_written(cx, s->where)) continue;
        for (uint32_t k = 0; k < all.count; k++) {
            const Stated *o = &all.items[k];
            if (o == s || o->proto != s->proto || (o->by == type && !comes_before(o, s))) continue;
            const GenSig *x = NULL, *y = NULL;
            const bool known = dcl_sig(cx, s->where, &x) && dcl_sig(cx, o->where, &y);
            const bool other = o->by == type && known && x != y;
            (void)ck_error(cx, s->where->kind == DCL_EXTENSION ? ck_loc(cx, s->where) : s->loc, other ? "redundant_conformance_conditional" : "redundant_conformance",
                           other ? "conflicting conformance of '%.*s' to protocol '%.*s'; there cannot be more than one conformance, even with different conditional bounds"
                                 : "redundant conformance of '%.*s' to protocol '%.*s'", NAME(type), NAME(s->proto));
            break;
        }
    }
}

/* ---- Members ---- */

static bool is_stored(const AstDecl *a, uint32_t binding) {
    const AstPatternBinding *b = &a->as.var_decl.bindings[binding];
    if (!b->has_accessor_block) return true;
    for (uint32_t i = 0; i < b->accessor_count; i++)
        if (!sv_eq_cstr(b->accessors[i].kind, "willSet") && !sv_eq_cstr(b->accessors[i].kind, "didSet")) return false;
    return b->accessor_count > 0;
}

/* An attribute of the module itself or a macro may add a body or accessors. */
static bool has_no_attrs(const AstDecl *a) { return a->attrs.count == 0; }

/* `var a`. In `var a, b: Int` the type counts for both (only for plain identifiers, and only when the
 * binding carrying `: T` has no initializer). */
static void check_annotation(OneCx *cx, const Dcl *d, uint32_t at, const AstPattern *pattern) {
    const AstPatternBinding *b = &d->ast->as.var_decl.bindings[at];
    if (!pattern || b->typed_by_getter || b->storage_of || !has_no_attrs(d->ast)) return;
    if (b->has_accessor_block || b->type || b->init) return;
    if (b->pattern && b->pattern->kind == PAT_IDENT) {
        for (uint32_t i = at + 1; i < d->ast->as.var_decl.binding_count; i++) {
            const AstPatternBinding *next = &d->ast->as.var_decl.bindings[i];
            if (next->init) break;
            if (next->type) return;
            if (!next->pattern || next->pattern->kind != PAT_IDENT) break;
        }
    } else if (d->sub > 0) {
        uint32_t prev_b = 0;
        const AstPattern *prev_p = NULL;
        if (dcl_name_at(d->ast, d->sub - 1, &prev_b, &prev_p) && prev_b == at) return;
    }
    (void)ck_error(cx, ck_loc(cx, d), "cannot_infer_type_for_pattern", "type annotation missing in pattern");
}

static void check_variable(OneCx *cx, const Dcl *d, const Dcl *type) {
    uint32_t binding = 0;
    const AstPattern *pattern = NULL;
    (void)dcl_name_at(d->ast, d->sub, &binding, &pattern);
    check_annotation(cx, d, binding, pattern);
    if (!type) return;
    const bool in_extension = d->parent->kind == DCL_EXTENSION;
    if (type->kind == DCL_PROTOCOL && !in_extension) {
        if (d->ast->as.var_decl.bindings[binding].has_accessor_block || !has_no_attrs(d->ast)) return;
        if (d->flags & DCL_F_LET)
            (void)ck_error(cx, ck_loc(cx, d), "protocol_property_must_be_computed_var",
                           "protocols cannot require properties to be immutable; declare read-only properties by using 'var' with a '{ get }' specifier");
        else
            (void)ck_error(cx, ck_loc(cx, d), "protocol_property_must_be_computed", "property in protocol must have explicit { get } or { get set } specifier");
        return;
    }
    if (d->flags & DCL_F_STATIC || !is_stored(d->ast, binding) || !has_no_attrs(d->ast)) return;
    if (in_extension) {
        const AstAttrList of = d->parent->ast->attrs;
        if (!dcl_has_attr(of, "@implementation") && !dcl_has_attr(of, "@_objcImplementation"))
            (void)ck_error(cx, ck_loc(cx, d), "extension_stored_property", "extensions must not contain stored properties");
    } else if (type->kind == DCL_ENUM) {
        (void)ck_error(cx, ck_loc(cx, d), "enum_stored_property", "enums must not contain stored properties");
    }
}

static void check_init(OneCx *cx, const Dcl *d, const Dcl *type) {
    if (!d->ast->as.func_decl.has_body && d->parent->kind != DCL_PROTOCOL && has_no_attrs(d->ast))
        (void)ck_error(cx, ck_loc(cx, d), "missing_initializer_def", "initializer requires a body");
    if (type->kind != DCL_CLASS || !(d->flags & DCL_F_REQUIRED) || !(dcl_mods(d) & MOD_REQUIRED)) return;
    /* Outside of the module only an open class has subclasses. */
    const DclAccess needed = type->access == DCL_OPEN ? DCL_PUBLIC : type->access > DCL_INTERNAL ? DCL_INTERNAL : type->access;
    const DclAccess has = dcl_formal_access(d);
    if (has < needed && !(has == DCL_PRIVATE && needed == DCL_FILEPRIVATE))
        (void)ck_error(cx, ck_loc(cx, d), "required_initializer_not_accessible", "'required' initializer must be accessible wherever class '%.*s' can be subclassed", NAME(type));
}

static void check_function(OneCx *cx, const Dcl *d, const Dcl *type) {
    const AstDecl *a = d->ast;
    const bool requirement = type && type->kind == DCL_PROTOCOL && d->parent->kind == DCL_PROTOCOL;
    if (!a->as.func_decl.has_body && !requirement && has_no_attrs(a))
        (void)ck_error(cx, ck_loc(cx, d), "func_decl_without_brace", "expected '{' in body of function declaration");
    if (!dl_is_operator(d)) return;
    if (!ck_check_operator(cx, d) || !type) return;
    const DclParam *params;
    uint32_t n;
    if (!dcl_params(cx, d, &params, &n)) return;
    for (uint32_t i = 0; i < n; i++) {
        const Ty *t = params[i].type;
        if (!ty_known(t)) return;
        if (t->kind == TY_METATYPE || t->kind == TY_EXIST_META) t = t->as.inner;
        if (t->kind == TY_SELF || t->kind == TY_ASSOC || t->kind == TY_OPAQUE || t->kind == TY_PACK_EXPANSION) return;
        if (t->kind == TY_NOMINAL && t->as.nominal.decl == type) return;
        if (type->kind != DCL_PROTOCOL) continue;
        if (t->kind == TY_PARAM && !t->as.param.depth) return;
        for (uint32_t k = 0; t->kind == TY_EXIST && k < t->as.exist.proto_count; k++)
            if (t->as.exist.protos[k] == type) return;
    }
    if (type->kind == DCL_PROTOCOL)
        (void)ck_error(cx, ck_loc(cx, d), "operator_in_unrelated_type", "member operator '%.*s' of protocol '%.*s' must have at least one argument of type 'Self'", NAME(d), NAME(type));
    else
        (void)ck_error(cx, ck_loc(cx, d), "operator_in_unrelated_type", "member operator '%.*s' must have at least one argument of type '%.*s'", NAME(d), NAME(type));
}

/* A name in a written type, anywhere in it. */
static bool mentions(const AstType *t, StrView name) {
    if (!t) return false;
    switch (t->kind) {
        case TYPE_NAMED:
            if (!t->as.named.base && sv_eq(t->as.named.name.name, name)) return true;
            for (uint32_t i = 0; i < t->as.named.generic_arg_count; i++)
                if (mentions(t->as.named.generic_args[i], name)) return true;
            return mentions(t->as.named.base, name);
        case TYPE_OPTIONAL: case TYPE_IUO: case TYPE_ARRAY: case TYPE_OPAQUE: case TYPE_EXISTENTIAL: case TYPE_SUPPRESSED:
        case TYPE_PACK_EXPANSION: case TYPE_PACK_ELEMENT:
            return mentions(t->as.unary.inner, name);
        case TYPE_DICT: return mentions(t->as.dict.key, name) || mentions(t->as.dict.value, name);
        case TYPE_TUPLE:
            for (uint32_t i = 0; i < t->as.tuple.elem_count; i++)
                if (mentions(t->as.tuple.elems[i].type, name)) return true;
            return false;
        case TYPE_FUNC:
            for (uint32_t i = 0; i < t->as.func.param_count; i++)
                if (mentions(t->as.func.params[i], name)) return true;
            return mentions(t->as.func.throws_type, name) || mentions(t->as.func.ret_type, name);
        case TYPE_COMPOSITION:
            for (uint32_t i = 0; i < t->as.comp.type_count; i++)
                if (mentions(t->as.comp.types[i], name)) return true;
            return false;
        case TYPE_ATTRIBUTED: return mentions(t->as.attributed.inner, name);
        case TYPE_METATYPE: return mentions(t->as.metatype.base, name);
        case TYPE_SELF: case TYPE_ANY: return false;
        default: return true;                                                /* not looked into: say nothing */
    }
}

/* A call could never say what such a parameter is. One that a requirement mentions may follow from another: left open. */
static void check_parameters_used(OneCx *cx, const Dcl *d) {
    const AstDecl *a = d->ast;
    const AstGenericClause *g = &a->as.func_decl.generics;
    for (uint32_t i = 0; i < g->param_count; i++) {
        const StrView name = g->params[i].name.name;
        bool used = mentions(a->as.func_decl.ret_type, name) || mentions(a->as.func_decl.throws_type, name);
        for (uint32_t k = 0; k < a->as.func_decl.param_count && !used; k++) used = mentions(a->as.func_decl.params[k].type, name);
        for (uint32_t k = 0; k < g->param_count && !used; k++) used = k != i && mentions(g->params[k].constraint, name);
        const AstWhereClause *wheres[] = {&g->where, &a->as.func_decl.where_clause};
        for (uint32_t w = 0; w < 2 && !used; w++)
            for (uint32_t k = 0; k < wheres[w]->req_count && !used; k++) {
                const AstGenericReq *r = &wheres[w]->reqs[k];
                /* `T: P` alone ties it to nothing. */
                used = (r->kind == REQ_SAME_TYPE && mentions(r->lhs, name)) || mentions(r->rhs, name);
            }
        if (!used) (void)ck_error(cx, g->params[i].name.loc, "unreferenced_generic_parameter", "generic parameter '%.*s' is not used in function signature",
                                  (int)name.len, name.ptr);
    }
}

/* ---- Generic parameter availability and same-type requirements ---- */

static uint32_t declared_availability(const OneCx *cx, const Dcl *d) {
    uint32_t version = 0;
    for (; d && d->kind != DCL_MODULE && in_module(d); d = d->parent) {
        const uint32_t own = dcl_written_system(cx, d);
        if (own > version) version = own;
    }
    return version;
}

static bool is_unavailable_here(const OneCx *cx, const Dcl *d) {
    for (; d && d->kind != DCL_MODULE && in_module(d); d = d->parent)
        if (dcl_says_unavailable(cx, d)) return true;
    return false;
}

static void check_value_generics(OneCx *cx, const Dcl *d) {
    const AstGenericClause *g = &d->ast->as.type_decl.generics;
    const uint32_t need = 26u << 16;
    if (!g->param_count || !cx->options->min_os || cx->options->min_os >= need || is_unavailable_here(cx, d)) return;
    if (declared_availability(cx, d) >= need) return;
    for (uint32_t i = 0; i < g->param_count; i++) {
        if (!g->params[i].is_value) continue;
        (void)ck_error(cx, g->params[i].name.loc, "availability_value_generic_type_only_version_newer",
                       "values in generic types are only available in %s 26.0.0 or newer", dcl_system_name(cx));
        return;
    }
}

static const AstType *unwrap_param_side(const AstType *t, bool *pack_syntax) {
    for (;;) {
        t = dcl_plain_type(t);
        if (!t) return NULL;
        if (t->kind == TYPE_TUPLE && t->as.tuple.elem_count == 1 && !t->as.tuple.elems[0].label.len) {
            t = t->as.tuple.elems[0].type;
            continue;
        }
        if (t->kind == TYPE_PACK_EXPANSION || t->kind == TYPE_PACK_ELEMENT) {
            if (pack_syntax) *pack_syntax = true;
            t = t->as.unary.inner;
            continue;
        }
        return t;
    }
}

static const AstGenericParam *find_own_param(const AstGenericClause *g, StrView name) {
    for (uint32_t i = 0; i < g->param_count; i++)
        if (sv_eq(g->params[i].name.name, name)) return &g->params[i];
    return NULL;
}

static bool is_outer_param(OneCx *cx, const Dcl *d, StrView name) {
    uint32_t depth = 0, index = 0;
    bool is_pack = false;
    for (const Dcl *p = d->parent; p && p->kind != DCL_MODULE; p = p->parent) {
        const Dcl *scope = p->kind == DCL_EXTENSION && dcl_rec(p)->body ? dcl_rec(p)->body->nominal : p;
        if (scope && dcl_generic_index(cx, scope, name, &depth, &index, &is_pack)) return true;
    }
    return false;
}

static bool is_concrete_type(OneCx *cx, const Dcl *d, const AstType *t) {
    t = dcl_plain_type(t);
    if (!t) return false;
    if (t->kind == TYPE_TUPLE && t->as.tuple.elem_count == 1 && !t->as.tuple.elems[0].label.len)
        return is_concrete_type(cx, d, t->as.tuple.elems[0].type);
    switch (t->kind) {
        case TYPE_ARRAY: case TYPE_DICT: case TYPE_OPTIONAL: case TYPE_IUO:
        case TYPE_TUPLE: case TYPE_FUNC: case TYPE_INLINE_ARRAY:
        case TYPE_EXISTENTIAL: case TYPE_COMPOSITION: case TYPE_METATYPE:
            return true;
        case TYPE_NAMED: {
            const Dcl *what = dcl_type_written(cx, t, d, dcl_rec(d)->in, false);
            if (!what) return false;
            if (dcl_is_type(what) || what->kind == DCL_PROTOCOL) return true;
            if (what->kind == DCL_TYPEALIAS) {
                const Ty *ty = dcl_type(cx, what);
                return ty_known(ty) && ty->kind != TY_PARAM && ty->kind != TY_ASSOC;
            }
            return false;
        }
        default: return false;
    }
}

static bool same_named_chain(const AstType *a, const AstType *b) {
    a = dcl_plain_type(a);
    b = dcl_plain_type(b);
    if (!a || !b || a->kind != TYPE_NAMED || b->kind != TYPE_NAMED) return false;
    if (!sv_eq(a->as.named.name.name, b->as.named.name.name)) return false;
    if (a->as.named.generic_arg_count || b->as.named.generic_arg_count) return false;
    if (!a->as.named.base && !b->as.named.base) return true;
    return a->as.named.base && b->as.named.base && same_named_chain(a->as.named.base, b->as.named.base);
}

static const Dcl *concrete_nominal_decl(OneCx *cx, const Dcl *d, const AstType *t) {
    t = dcl_plain_type(t);
    if (!t || t->kind != TYPE_NAMED) return NULL;
    const Dcl *what = dcl_type_written(cx, t, d, dcl_rec(d)->in, false);
    if (!what) return NULL;
    if (dcl_is_type(what)) return what;
    if (what->kind == DCL_TYPEALIAS) {
        const Ty *ty = dcl_type(cx, what);
        if (ty_known(ty) && ty->kind == TY_NOMINAL) return ty->as.nominal.decl;
    }
    return NULL;
}

static void check_same_type_reqs(OneCx *cx, const Dcl *d, const AstGenericClause *g, const AstWhereClause *w) {
    if (!g || !g->param_count) return;
    if (cx->options->language_mode >= 6 || (cx->options->warnings_as_errors && !cx->options->suppress_warnings)) {
        for (uint32_t i = 0; i < g->param_count; i++) {
            if (is_outer_param(cx, d, g->params[i].name.name))
                (void)ck_error(cx, g->params[i].name.loc, "shadowed_generic_param",
                               "generic parameter '%.*s' shadows generic parameter from outer scope with the same name",
                               (int)g->params[i].name.name.len, g->params[i].name.name.ptr);
        }
    }
    typedef struct BoundTo { const AstType *subject; const Dcl *nominal; } BoundTo;
    ONE_VEC(BoundTo) concrete_bounds = {0};
    const AstWhereClause *wheres[] = {&g->where, w};
    for (uint32_t wi = 0; wi < 2; wi++) {
        if (!wheres[wi]) continue;
        for (uint32_t i = 0; i < wheres[wi]->req_count; i++) {
            const AstGenericReq *r = &wheres[wi]->reqs[i];
            if (r->kind != REQ_SAME_TYPE) continue;
            bool lp = false, rp = false;
            const AstType *lt = unwrap_param_side(r->lhs, &lp), *rt = unwrap_param_side(r->rhs, &rp);
            if (!lt || !rt) continue;
            const bool l_bare = lt->kind == TYPE_NAMED && !lt->as.named.base && !lt->as.named.generic_arg_count;
            const bool r_bare = rt->kind == TYPE_NAMED && !rt->as.named.base && !rt->as.named.generic_arg_count;
            const AstGenericParam *l_own = l_bare ? find_own_param(g, lt->as.named.name.name) : NULL;
            const AstGenericParam *r_own = r_bare ? find_own_param(g, rt->as.named.name.name) : NULL;
            const bool l_outer = !l_own && l_bare && is_outer_param(cx, d, lt->as.named.name.name);
            const bool r_outer = !r_own && r_bare && is_outer_param(cx, d, rt->as.named.name.name);
            const bool l_param = l_own != NULL || l_outer, r_param = r_own != NULL || r_outer;
            if (l_param && r_param) {
                if ((l_own || r_own) && !sv_eq(lt->as.named.name.name, rt->as.named.name.name) && cx->options->language_mode >= 6)
                    (void)ck_error(cx, ck_loc(cx, d), "requires_generic_params_made_equal",
                                   "same-type requirement makes generic parameters '%.*s' and '%.*s' equivalent",
                                   (int)rt->as.named.name.name.len, rt->as.named.name.name.ptr,
                                   (int)lt->as.named.name.name.len, lt->as.named.name.name.ptr);
                continue;
            }
            const AstGenericParam *own = l_own ? l_own : r_own;
            const AstType *other = l_own ? r->rhs : r->lhs;
            if (own && !own->is_value && is_concrete_type(cx, d, other)) {
                if (own->is_pack) {
                    (void)ck_error(cx, other->loc, "unsupported_pack_same_type",
                                   "same-type requirements between packs and concrete types are not yet supported");
                } else if (mentions(other, own->name.name)) {
                    (void)ck_error(cx, ck_loc(cx, d), "requirement_machine_completion_failed",
                                   "generic signature could not be resolved because requirement is recursive");
                } else if (cx->options->language_mode >= 6) {
                    (void)ck_error(cx, ck_loc(cx, d), "requires_generic_param_made_equal_to_concrete",
                                   "same-type requirement makes generic parameter '%.*s' non-generic",
                                   (int)own->name.name.len, own->name.name.ptr);
                }
                continue;
            }
            /* Conflicting same-type constraints on the same dependent member (e.g. `T.A == Int, T.A == String`). */
            const AstType *lplain = dcl_plain_type(r->lhs), *rplain = dcl_plain_type(r->rhs);
            const AstType *dep = NULL, *conc_t = NULL;
            if (lplain && lplain->kind == TYPE_NAMED && lplain->as.named.base && (!rplain || rplain->kind != TYPE_NAMED || !rplain->as.named.base)) {
                dep = lplain; conc_t = rplain;
            } else if (rplain && rplain->kind == TYPE_NAMED && rplain->as.named.base && (!lplain || lplain->kind != TYPE_NAMED || !lplain->as.named.base)) {
                dep = rplain; conc_t = lplain;
            }
            const Dcl *nom = dep ? concrete_nominal_decl(cx, d, conc_t) : NULL;
            if (dep && nom) {
                for (uint32_t k = 0; k < concrete_bounds.count; k++) {
                    if (same_named_chain(concrete_bounds.items[k].subject, dep) && concrete_bounds.items[k].nominal != nom) {
                        (void)ck_error(cx, ck_loc(cx, d), "requirement_conflict",
                                       "no type can satisfy conflicting same-type requirements '%.*s' and '%.*s'",
                                       NAME(concrete_bounds.items[k].nominal), NAME(nom));
                        break;
                    }
                }
                *ONE_PUSH(cx->scratch, &concrete_bounds) = (BoundTo){dep, nom};
            }
        }
    }
}

void ck_check_member(OneCx *cx, const Dcl *d) {
    const Dcl *type = d->parent->kind == DCL_MODULE ? NULL : dcl_nominal(cx, d);
    if (d->parent->kind != DCL_MODULE && !type) return;                      /* of a type that is not known */
    switch (d->kind) {
        case DCL_VAR: check_variable(cx, d, type); return;
        case DCL_INIT:
            if (type) check_init(cx, d, type);
            check_parameters_used(cx, d);
            check_same_type_reqs(cx, d, &d->ast->as.func_decl.generics, &d->ast->as.func_decl.where_clause);
            return;
        case DCL_SUBSCRIPT:
            check_parameters_used(cx, d);
            check_same_type_reqs(cx, d, &d->ast->as.func_decl.generics, &d->ast->as.func_decl.where_clause);
            return;
        case DCL_FUNC:
            check_function(cx, d, type);
            check_parameters_used(cx, d);
            check_same_type_reqs(cx, d, &d->ast->as.func_decl.generics, &d->ast->as.func_decl.where_clause);
            return;
        case DCL_DEINIT:
            if (type && type->kind == DCL_ENUM && type->flags & DCL_F_NONCOPYABLE)
                (void)ck_error(cx, ck_loc(cx, d), "destructor_decl_on_noncopyable_enum", "deinitializers are not yet supported on noncopyable enums");
            if (type && (type->kind == DCL_STRUCT || type->kind == DCL_ENUM) && !(type->flags & DCL_F_NONCOPYABLE))
                (void)ck_error(cx, ck_loc(cx, d), "copyable_illegal_deinit", "deinitializer cannot be declared in %s '%.*s' that conforms to 'Copyable'",
                               type->kind == DCL_STRUCT ? "struct" : "enum", NAME(type));
            return;
        default: return;
    }
}

/* ---- What an attribute asks of its type ---- */

typedef enum Level { OF_VALUES, OF_THE_TYPE, OF_EITHER } Level;

/* True only if it is known that neither the type nor an extension has one. */
static bool has_none(OneCx *cx, const Dcl *type, const char *name, Level level) {
    DclList found;
    if (!dcl_lookup(cx, type, sv_from_cstr(name), &found)) return false;
    for (uint32_t i = 0; i < found.count; i++)
        if (level == OF_EITHER || ((found.items[i]->flags & DCL_F_STATIC) != 0) == (level == OF_THE_TYPE)) return false;
    return true;
}

static void check_role(OneCx *cx, const Dcl *d) {
    const AstDecl *a = d->ast;
    for (uint32_t i = 0; i < a->attrs.count; i++) {
        const AstAttr *at = &a->attrs.items[i];
        if (a->as.type_decl.inherit_count) return;                           /* it may have the member from there */
        if (sv_eq_cstr(at->name, "@propertyWrapper") && has_none(cx, d, "wrappedValue", OF_VALUES))
            (void)ck_error(cx, ck_loc(cx, d), "property_wrapper_no_value_property", "property wrapper type '%.*s' does not contain a non-static property named 'wrappedValue'", NAME(d));
        else if (sv_eq_cstr(at->name, "@resultBuilder") && has_none(cx, d, "buildBlock", OF_THE_TYPE) && has_none(cx, d, "buildPartialBlock", OF_THE_TYPE))
            (void)ck_error(cx, ck_loc(cx, d), "result_builder_static_buildblock_or_buildpartialblock",
                           "result builder must provide at least one static 'buildBlock' method, or both 'buildPartialBlock(first:)' and 'buildPartialBlock(accumulated:next:)'");
        else if (sv_eq_cstr(at->name, "@dynamicMemberLookup") && has_none(cx, d, "subscript", OF_EITHER))
            (void)ck_error(cx, at->loc, "invalid_dynamic_member_lookup_type",
                           "'@dynamicMemberLookup' requires '%.*s' to have a 'subscript(dynamicMember:)' method that accepts either 'ExpressibleByStringLiteral' or a key path", NAME(d));
        else if (sv_eq_cstr(at->name, "@dynamicCallable") && has_none(cx, d, "dynamicallyCall", OF_VALUES))
            (void)ck_error(cx, at->loc, "invalid_dynamic_callable_type",
                           "'@dynamicCallable' requires '%.*s' to have either a valid 'dynamicallyCall(withArguments:)' method or 'dynamicallyCall(withKeywordArguments:)' method", NAME(d));
    }
}

void ck_check_type(OneCx *cx, const Dcl *d) {
    const Dcl *type = d->kind == DCL_EXTENSION ? dcl_rec(d)->body->nominal : d;
    if (!type) return;
    if (d->kind == DCL_EXTENSION && d->ast && d->ast->as.type_decl.ext_type) {
        const AstType *ext = dcl_plain_type(d->ast->as.type_decl.ext_type);
        (void)ck_check_available(cx, type, d, ext ? ext->loc : ck_loc(cx, d));
    }
    if (d->kind != DCL_EXTENSION && d->kind != DCL_PROTOCOL && d->ast) {
        check_value_generics(cx, d);
        check_same_type_reqs(cx, d, &d->ast->as.type_decl.generics, &d->ast->as.type_decl.where_clause);
    }
    if (d->kind == DCL_CLASS && is_circular(cx, d)) return;
    check_clause(cx, d, type);
    if (d->kind != DCL_EXTENSION) check_role(cx, d);
}

void ck_check_stated(OneCx *cx, const Dcl *type) { check_stated(cx, type); }

/* ---- Aliases ---- */

typedef ONE_VEC(const Dcl *) Met;

static bool leads_to(OneCx *cx, const AstType *t, const Dcl *at, const Dcl *start, Met *met) {
    if (!t) return false;
    switch (t->kind) {
        case TYPE_NAMED: {
            for (uint32_t i = 0; i < t->as.named.generic_arg_count; i++)
                if (leads_to(cx, t->as.named.generic_args[i], at, start, met)) return true;
            if (t->as.named.base) return false;
            const Dcl *d = dcl_type_written(cx, t, at, dcl_rec(at)->in, false);
            if (!d || d->kind != DCL_TYPEALIAS || !in_module(d) || !d->ast) return false;
            if (d == start) return true;
            for (uint32_t i = 0; i < met->count; i++)
                if (met->items[i] == d) return false;
            *ONE_PUSH(cx->scratch, met) = d;
            return leads_to(cx, d->ast->as.alias_decl.aliased_type, d, start, met);
        }
        case TYPE_OPTIONAL: case TYPE_IUO: case TYPE_ARRAY: return leads_to(cx, t->as.unary.inner, at, start, met);
        case TYPE_COMPOSITION:
            for (uint32_t i = 0; i < t->as.comp.type_count; i++)
                if (leads_to(cx, t->as.comp.types[i], at, start, met)) return true;
            return false;
        case TYPE_DICT: return leads_to(cx, t->as.dict.key, at, start, met) || leads_to(cx, t->as.dict.value, at, start, met);
        case TYPE_TUPLE:
            for (uint32_t i = 0; i < t->as.tuple.elem_count; i++)
                if (leads_to(cx, t->as.tuple.elems[i].type, at, start, met)) return true;
            return false;
        default: return false;
    }
}

/* Stock names the first alias of a circle. */
void ck_check_alias(OneCx *cx, const Dcl *d) {
    check_same_type_reqs(cx, d, &d->ast->as.alias_decl.generics, &d->ast->as.alias_decl.where_clause);
    Met met = {0};
    if (!leads_to(cx, d->ast->as.alias_decl.aliased_type, d, d, &met)) return;
    for (uint32_t i = 0; i < met.count; i++) {
        const Dcl *o = met.items[i];
        Met again = {0};
        if ((o->file < d->file || (o->file == d->file && o->loc.offset < d->loc.offset)) && leads_to(cx, o->ast->as.alias_decl.aliased_type, o, o, &again)) return;
    }
    (void)ck_error(cx, ck_loc(cx, d), "recursive_decl_reference", "type alias '%.*s' references itself", NAME(d));
}
