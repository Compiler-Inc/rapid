/* Property wrappers: `@W var x: T = v` becomes the storage `private var _x: W<T> = W<T>(wrappedValue: v)`, the computed
 * property `x` and, if the wrapper has a `projectedValue`, the computed property `$x`. The same for local variables and
 * for parameters of functions and closures.
 *
 * What the storage changes for the rest of a type is made explicit too:
 * - the memberwise initializer of a struct, which takes `x` and not `_x`;
 * - assignments to `x` in an initializer: up to the point where all of `self` is initialized they make a new wrapper.
 *   `x` gets an init accessor for that, and who checks what is initialized picks it or the setter. For a local variable
 *   there is no such accessor, so its first assignments are rewritten here;
 * - the coding keys, which say "x" for the storage `_x`.
 *
 * The rules were found by asking the reference compiler (tests/test_desugar_wrapper.c has the programs). */

#include "desugar.h"
#include <ctype.h>
#include <stdlib.h>
#include <string.h>

#define PASS "property wrappers"

/* One wrapper of a composition: `@A @B var x: T` has the levels A<B<T>> and B<T>. */
typedef struct Level {
    const DsWrapper *w;
    const AstAttr *attr;
    AstCallArg *args;
    uint32_t arg_count;
    AstType *type;
} Level;

/* How the storage gets its first value. */
typedef enum Start {
    START_NONE,             /* by an initializer or a later assignment */
    START_VALUE,            /* W(wrappedValue: value, args) */
    START_ARGS,             /* W(args) */
    START_DEFAULT,          /* W() */
} Start;

typedef enum Where { IN_STRUCT, IN_CLASS, IN_ACTOR, IN_STATIC, IN_LOCAL, IN_PARAM } Where;

typedef struct Wrap {
    AstDecl *decl;          /* NULL for a parameter */
    SrcLoc loc;
    AstIdent name;
    StrView storage, projection;
    Level *levels;          /* outermost first */
    uint32_t depth;
    AstAttrList others;     /* the attributes that are no wrappers */
    AstType *value_type;    /* NULL if later stages find it; the types of the levels are as they are written then */
    AstExpr *value;         /* only with START_VALUE */
    Start start;
    Where where;
    AstType *owner;         /* the class, for key paths; NULL if the wrapper does not want the enclosing instance */
    DsWrapperActor type_actor, value_actor, projected_actor;
    bool drop_start;        /* the initializers assign the first value instead */
    bool keep_moved;        /* keep the initial value on the storage (with init_is_moved) for derived init(from:) */
    bool infers;            /* no declaration says the type of the storage */
    bool only_setter;       /* no initializer can assign it: an init accessor would change the implicit one */
} Wrap;

typedef struct TypeInfo TypeInfo;

typedef struct Pass {
    DsCtx *c;
    SourceFile *sf;
    DsVec types;            /* TypeInfo: structs whose extensions may have initializers */
    DsVec funcs;            /* AstDecl: every function of the file, for `-> Never` */
    DsVec nominals;         /* AstDecl: every type and alias of the file */
    DsVec key_users;        /* AstDecl: types and extensions with the name `CodingKeys` in an expression or a type */
    bool key_users_noted;
    bool keys_of_others;    /* the name is also used as a member, `X.CodingKeys`: of which type is not known */
    bool ok;
} Pass;

/* ---- Small helpers ---- */

static bool refuse(Pass *p, SrcLoc loc, const char *why) {
    p->ok = false;
    return ds_refuse(p->c, PASS, loc, why);
}

static bool refuse_named(Pass *p, SrcLoc loc, const char *before, StrView name, const char *after) {
    size_t a = strlen(before), b = strlen(after);
    char *text = (char *)arena_alloc(p->c->arena, a + name.len + b + 1, 1);
    memcpy(text, before, a);
    memcpy(text + a, name.ptr, name.len);
    memcpy(text + a + name.len, after, b + 1);
    return refuse(p, loc, text);
}

static StrView joined(DsCtx *c, const char *before, StrView name) {
    size_t n = strlen(before);
    char *text = (char *)arena_alloc(c->arena, n + name.len + 1, 1);
    memcpy(text, before, n);
    memcpy(text + n, name.ptr, name.len);
    text[n + name.len] = '\0';
    return sv_make(text, (uint32_t)(n + name.len));
}

static StrView bare_attr_name(const AstAttr *a) {
    bool at = a->name.len > 0 && a->name.ptr[0] == '@';
    return at ? sv_make(a->name.ptr + 1, a->name.len - 1) : a->name;
}

static bool sv_among(StrView s, const char *const *names) {
    for (; *names; names++) {
        if (sv_eq_cstr(s, *names)) return true;
    }
    return false;
}

static bool is_statement_expr(const AstExpr *e) {
    return e && (e->kind == EXPR_IF || e->kind == EXPR_SWITCH || e->kind == EXPR_DO);
}

static bool is_type_kind(AstDeclKind k) {
    return k == DECL_STRUCT || k == DECL_CLASS || k == DECL_ACTOR || k == DECL_ENUM || k == DECL_PROTOCOL ||
           k == DECL_EXTENSION;
}

static bool is_static(const AstDecl *d) {
    return (d->mods & (MOD_STATIC | MOD_CLASS)) != 0;
}

static bool is_observer(const AstAccessor *a) {
    return sv_eq_cstr(a->kind, "willSet") || sv_eq_cstr(a->kind, "didSet");
}

static bool is_computed(const AstPatternBinding *b) {
    for (uint32_t i = 0; i < b->accessor_count; i++) {
        if (!is_observer(&b->accessors[i])) return true;
    }
    return b->has_accessor_block && b->accessor_count == 0;
}

static bool is_optional_sugar(const AstType *t) {
    return t && (t->kind == TYPE_OPTIONAL || t->kind == TYPE_IUO);
}

static AstAttr language_attr(const char *name, SrcLoc loc) {
    AstAttr a = { .name = sv_from_cstr(name), .raw_args = sv_empty(), .loc = loc };
    return a;
}

static void add_attr(DsCtx *c, AstAttrList *list, AstAttr attr) {
    AstAttr *items = ARENA_ALLOC_N(c->arena, AstAttr, list->count + 1);
    if (list->count > 0) memcpy(items, list->items, sizeof(AstAttr) * list->count);
    items[list->count] = attr;
    list->items = items;
    list->count++;
}

static AstExpr *member_ident(DsCtx *c, AstExpr *base, AstIdent name, SrcLoc loc) {
    AstExpr *e = ds_member_sv(c, base, name.name, loc);
    e->as.member.member.backticked = name.backticked;
    return e;
}

static AstExpr *assign_member(DsCtx *c, AstIdent name, AstExpr *value, SrcLoc loc) {
    return ds_assign(c, member_ident(c, ds_self(c, loc), name, loc), value, loc);
}

/* The same with a value that the source has at the property, where a bare name means a static member. */
static AstStmt *assign_initial(DsCtx *c, AstExpr *place, AstExpr *value, SrcLoc loc) {
    AstExpr *assign = ds_assign(c, place, value, loc);
    assign->as.op_expr.is_initial = true;
    return ds_expr_stmt(c, assign);
}

/* ---- Attributes ---- */

typedef enum AttrClass { ATTR_PLAIN, ATTR_WRAPPER, ATTR_BUILDER, ATTR_UNKNOWN } AttrClass;

static AttrClass classify(const Pass *p, const AstAttr *a, const DsWrapper **w) {
    const DsFacts *f = p->c->facts;
    *w = f->wrapper ? f->wrapper(f->ctx, a) : NULL;
    if (*w) return ATTR_WRAPPER;
    if (f->plain_attr && f->plain_attr(f->ctx, a)) return ATTR_PLAIN;
    if (f->is_builder && f->is_builder(f->ctx, a)) return ATTR_BUILDER;
    if (f->builder && f->builder(f->ctx, a)) return ATTR_BUILDER;
    return ATTR_UNKNOWN;
}

/* The number of wrappers among the attributes, or -1 after a refusal. */
static int count_wrappers(Pass *p, const AstAttrList *attrs) {
    int count = 0;
    for (uint32_t i = 0; i < attrs->count; i++) {
        const DsWrapper *w;
        AttrClass k = classify(p, &attrs->items[i], &w);
        if (k == ATTR_WRAPPER) count++;
        if (k == ATTR_UNKNOWN) {
            refuse_named(p, attrs->items[i].loc, "whether ", attrs->items[i].name, " is a property wrapper is not known");
            return -1;
        }
    }
    return count;
}

/* Attributes in capitals that are part of the language, and so no global actors. */
static bool is_global_actor(const Pass *p, const AstAttr *a) {
    static const char *const k_no_actors[] = { "NSManaged", "NSCopying", "IBOutlet", "IBInspectable", "GKInspectable",
                                               "IBAction", "IBSegueAction", "Sendable", "IBDesignable",
                                               "NSApplicationMain", "UIApplicationMain", NULL };
    StrView name = bare_attr_name(a);
    if (sv_eq_cstr(name, "MainActor")) return true;
    if (name.len == 0 || sv_among(name, k_no_actors)) return false;
    bool qualified = memchr(name.ptr, '.', name.len) != NULL;
    if (!qualified && (name.ptr[0] < 'A' || name.ptr[0] > 'Z')) return false;
    const DsWrapper *w;
    return classify(p, a, &w) == ATTR_PLAIN;
}

static const AstAttr *actor_among(const Pass *p, const AstAttrList *attrs) {
    for (uint32_t i = 0; i < attrs->count; i++) {
        if (is_global_actor(p, &attrs->items[i])) return &attrs->items[i];
    }
    return NULL;
}

static bool same_actor(const AstAttr *a, const AstAttr *b) {
    return a && b && sv_eq(bare_attr_name(a), bare_attr_name(b));
}

static bool before_concurrency(const AstAttrList *attrs) {
    for (uint32_t i = 0; i < attrs->count; i++)
        if (sv_eq_cstr(attrs->items[i].name, "@preconcurrency")) return true;
    return false;
}

static DsWrapperActor actor_on(const Pass *p, const AstDecl *d) {
    if (!d) return (DsWrapperActor){0};
    return (DsWrapperActor){actor_among(p, &d->attrs), before_concurrency(&d->attrs)};
}

static void add_actor(DsCtx *c, AstAttrList *attrs, DsWrapperActor actor) {
    add_attr(c, attrs, *actor.attr);
    if (actor.older && !before_concurrency(attrs)) add_attr(c, attrs, language_attr("@preconcurrency", actor.attr->loc));
}

static AstDecl *member_var(const AstDecl *type, const char *name) {
    for (uint32_t i = 0; type && i < type->as.type_decl.member_count; i++) {
        AstDecl *m = type->as.type_decl.members[i];
        if ((m->kind != DECL_VAR && m->kind != DECL_LET) || is_static(m)) continue;
        for (uint32_t j = 0; j < m->as.var_decl.binding_count; j++) {
            const AstPattern *pat = m->as.var_decl.bindings[j].pattern;
            if (pat && pat->kind == PAT_IDENT && sv_eq_cstr(pat->as.ident.name, name)) return m;
        }
    }
    return NULL;
}

/* ---- Types ---- */

/* What the generic parameters of a wrapper stand for at one use. */
typedef struct Bound {
    DsCtx *c;
    const DsWrapper *w;
    uint32_t count;
    AstType **types;
    AstType *self_type;     /* what the wrapper itself is there, once that is known */
} Bound;

static StrView param_name(const DsWrapper *w, uint32_t i) {
    if (w->decl) return w->decl->as.type_decl.generics.params[i].name.name;
    return w->param_names[i];
}

static bool names_param(const Bound *b, const AstType *t, uint32_t *index) {
    if (t->kind != TYPE_NAMED || t->as.named.base || t->as.named.generic_arg_count > 0) return false;
    for (uint32_t i = 0; i < b->count; i++) {
        if (!sv_eq(param_name(b->w, i), t->as.named.name.name)) continue;
        *index = i;
        return true;
    }
    return false;
}

static bool same_type(const AstType *a, const AstType *b);

static bool same_type_lists(AstType *const *a, uint32_t a_count, AstType *const *b, uint32_t b_count) {
    if (a_count != b_count) return false;
    for (uint32_t i = 0; i < a_count; i++) {
        if (!same_type(a[i], b[i])) return false;
    }
    return true;
}

/* The sugar for `t`, if it is written in full: `Optional<X>`, `Array<X>`, `Dictionary<K, V>` (possibly `Swift.`). */
static AstTypeKind sugar_kind(const AstType *t) {
    if (t->kind != TYPE_NAMED) return t->kind;
    if (t->as.named.base) {
        const AstType *b = t->as.named.base;
        if (b->kind != TYPE_NAMED || b->as.named.base || !sv_eq_cstr(b->as.named.name.name, "Swift"))
            return TYPE_NAMED;
    }
    StrView n = t->as.named.name.name;
    uint32_t args = t->as.named.generic_arg_count;
    if (args == 1 && sv_eq_cstr(n, "Optional")) return TYPE_OPTIONAL;
    if (args == 1 && sv_eq_cstr(n, "Array")) return TYPE_ARRAY;
    if (args == 2 && sv_eq_cstr(n, "Dictionary")) return TYPE_DICT;
    return TYPE_NAMED;
}

static AstType *sugar_part(const AstType *t, uint32_t i) {
    if (t->kind == TYPE_NAMED) return t->as.named.generic_args[i];
    if (t->kind == TYPE_DICT) return i == 0 ? t->as.dict.key : t->as.dict.value;
    return t->as.unary.inner;
}

static bool same_type(const AstType *a, const AstType *b) {
    if (!a || !b) return a == b;
    AstTypeKind k = sugar_kind(a);
    if (k != sugar_kind(b)) return false;
    switch (k) {
        case TYPE_OPTIONAL: case TYPE_ARRAY: return same_type(sugar_part(a, 0), sugar_part(b, 0));
        case TYPE_DICT:
            return same_type(sugar_part(a, 0), sugar_part(b, 0)) && same_type(sugar_part(a, 1), sugar_part(b, 1));
        case TYPE_NAMED:
            return sv_eq(a->as.named.name.name, b->as.named.name.name) && same_type(a->as.named.base, b->as.named.base) &&
                   same_type_lists(a->as.named.generic_args, a->as.named.generic_arg_count, b->as.named.generic_args,
                                   b->as.named.generic_arg_count);
        case TYPE_IUO: case TYPE_EXISTENTIAL: return same_type(a->as.unary.inner, b->as.unary.inner);
        case TYPE_SELF: case TYPE_ANY: return true;
        case TYPE_TUPLE:
            if (a->as.tuple.elem_count != b->as.tuple.elem_count) return false;
            for (uint32_t i = 0; i < a->as.tuple.elem_count; i++) {
                if (!sv_eq(a->as.tuple.elems[i].label, b->as.tuple.elems[i].label)) return false;
                if (!same_type(a->as.tuple.elems[i].type, b->as.tuple.elems[i].type)) return false;
            }
            return true;
        default: return false;
    }
}

/* Finds what the parameters must be for `pattern`, a type in the wrapper, to be `t`. */
static bool unify(Bound *b, const AstType *pattern, AstType *t) {
    if (!pattern || !t) return false;
    uint32_t index;
    if (names_param(b, pattern, &index)) {
        if (b->types[index]) return same_type(b->types[index], t);
        b->types[index] = t;
        return true;
    }
    AstTypeKind k = sugar_kind(pattern);
    if (k == TYPE_FUNC && t->kind == TYPE_FUNC) {
        const AstType *f = pattern;
        if (f->as.func.param_count != t->as.func.param_count || f->as.func.is_async != t->as.func.is_async ||
            f->as.func.is_throws != t->as.func.is_throws || f->as.func.throws_type || t->as.func.throws_type) {
            return false;
        }
        for (uint32_t i = 0; i < f->as.func.param_count; i++) {
            if (!unify(b, f->as.func.params[i], t->as.func.params[i])) return false;
        }
        return unify(b, f->as.func.ret_type, t->as.func.ret_type);
    }
    if (k != sugar_kind(t)) return false;
    switch (k) {
        case TYPE_OPTIONAL: case TYPE_ARRAY: return unify(b, sugar_part(pattern, 0), sugar_part(t, 0));
        case TYPE_DICT:
            return unify(b, sugar_part(pattern, 0), sugar_part(t, 0)) && unify(b, sugar_part(pattern, 1), sugar_part(t, 1));
        case TYPE_NAMED:
            if (!sv_eq(pattern->as.named.name.name, t->as.named.name.name) || pattern->as.named.base ||
                t->as.named.base || pattern->as.named.generic_arg_count != t->as.named.generic_arg_count) {
                return false;
            }
            for (uint32_t i = 0; i < pattern->as.named.generic_arg_count; i++) {
                if (!unify(b, pattern->as.named.generic_args[i], t->as.named.generic_args[i])) return false;
            }
            return true;
        default: return same_type(pattern, t);
    }
}

static bool declares_type(const AstDecl *type, StrView name) {
    for (uint32_t i = 0; i < type->as.type_decl.member_count; i++) {
        const AstDecl *m = type->as.type_decl.members[i];
        if (m->kind == DECL_TYPEALIAS && sv_eq(m->as.alias_decl.name.name, name)) return true;
        if (is_type_kind(m->kind) && m->kind != DECL_EXTENSION && sv_eq(m->as.type_decl.name.name, name)) return true;
    }
    return false;
}

static AstType *resolved(Bound *b, const AstType *t, bool *clear);

static AstType **resolved_list(Bound *b, AstType *const *types, uint32_t count, bool *clear) {
    AstType **out = count ? ARENA_ALLOC_N(b->c->arena, AstType *, count) : NULL;
    for (uint32_t i = 0; i < count; i++) out[i] = resolved(b, types[i], clear);
    return out;
}

/* A type written in the wrapper as the user of the wrapper would write it. *clear becomes false if that is not known. */
static AstType *resolved(Bound *b, const AstType *t, bool *clear) {
    if (!t) return NULL;
    uint32_t index;
    if (names_param(b, t, &index)) {
        if (!b->types[index]) *clear = false;
        return b->types[index] ? ds_clone_type(b->c, b->types[index]) : NULL;
    }
    AstType *copy = ds_clone_type(b->c, t);
    switch (t->kind) {
        case TYPE_SELF:
            if (!b->self_type) *clear = false;
            return b->self_type ? ds_clone_type(b->c, b->self_type) : copy;
        case TYPE_NAMED: {
            StrView name = t->as.named.name.name;
            const AstDecl *d = b->w->decl;
            if (!t->as.named.base && d && sv_eq(d->as.type_decl.name.name, name) && t->as.named.generic_arg_count == 0) {
                if (!b->self_type) *clear = false;
                return b->self_type ? ds_clone_type(b->c, b->self_type) : copy;
            }
            copy->as.named.generic_args =
                resolved_list(b, t->as.named.generic_args, t->as.named.generic_arg_count, clear);
            if (t->as.named.base) {
                copy->as.named.base = resolved(b, t->as.named.base, clear);
            } else if (d && declares_type(d, name)) {
                if (!b->self_type) *clear = false;
                else copy->as.named.base = ds_clone_type(b->c, b->self_type);
            }
            return copy;
        }
        case TYPE_OPTIONAL: case TYPE_IUO: case TYPE_ARRAY: case TYPE_EXISTENTIAL:
            copy->as.unary.inner = resolved(b, t->as.unary.inner, clear);
            return copy;
        case TYPE_DICT:
            copy->as.dict.key = resolved(b, t->as.dict.key, clear);
            copy->as.dict.value = resolved(b, t->as.dict.value, clear);
            return copy;
        case TYPE_TUPLE:
            for (uint32_t i = 0; i < t->as.tuple.elem_count; i++) {
                copy->as.tuple.elems[i].type = resolved(b, t->as.tuple.elems[i].type, clear);
            }
            return copy;
        case TYPE_FUNC:
            copy->as.func.params = resolved_list(b, t->as.func.params, t->as.func.param_count, clear);
            copy->as.func.throws_type = resolved(b, t->as.func.throws_type, clear);
            copy->as.func.ret_type = resolved(b, t->as.func.ret_type, clear);
            return copy;
        case TYPE_COMPOSITION:
            copy->as.comp.types = resolved_list(b, t->as.comp.types, t->as.comp.type_count, clear);
            return copy;
        case TYPE_ATTRIBUTED:
            copy->as.attributed.inner = resolved(b, t->as.attributed.inner, clear);
            return copy;
        case TYPE_METATYPE:
            copy->as.metatype.base = resolved(b, t->as.metatype.base, clear);
            return copy;
        case TYPE_ANY: return copy;
        default: *clear = false; return copy;
    }
}

static bool has_known_params(const DsWrapper *w) {
    if (w->generic_param_count == 0) return true;
    if (!w->decl) return w->param_names != NULL;
    const AstGenericClause *g = &w->decl->as.type_decl.generics;
    if (g->param_count != w->generic_param_count) return false;
    for (uint32_t i = 0; i < g->param_count; i++) {
        if (g->params[i].is_pack) return false;
    }
    return true;
}

static Bound bound_to(DsCtx *c, const DsWrapper *w, const AstType *type) {
    Bound b = { .c = c, .w = w, .count = w->generic_param_count };
    b.types = b.count ? ARENA_ALLOC_N(c->arena, AstType *, b.count) : NULL;
    if (type && type->kind == TYPE_NAMED && type->as.named.generic_arg_count == b.count) {
        for (uint32_t i = 0; i < b.count; i++) b.types[i] = type->as.named.generic_args[i];
        b.self_type = ds_clone_type(c, type);
    }
    return b;
}

static bool is_spelled_in_full(const DsWrapper *w) {
    return w->generic_param_count == 0 || w->type->as.named.generic_arg_count == w->generic_param_count;
}

/* The type of `wrappedValue` or `projectedValue` of a wrapper whose own type is known. NULL if it is not clear. */
static AstType *type_in(DsCtx *c, const DsWrapper *w, const AstType *type, const AstType *declared) {
    if (!declared) return NULL;
    Bound b = bound_to(c, w, type);
    if (!b.self_type) return NULL;
    bool clear = true;
    AstType *t = resolved(&b, declared, &clear);
    return clear ? t : NULL;
}

/* The type of a wrapper around a `value`: `W<Int>` around an Int. NULL if the value does not decide it. */
static AstType *type_around(DsCtx *c, const DsWrapper *w, AstType *value) {
    if (is_spelled_in_full(w)) return ds_clone_type(c, w->type);
    if (w->type->as.named.generic_arg_count > 0) return NULL;
    Bound b = bound_to(c, w, NULL);
    /* `T!` is no type of its own. */
    if (value->kind == TYPE_IUO) value = ds_unary_type(c, TYPE_OPTIONAL, value->as.unary.inner, value->loc);
    if (!unify(&b, w->wrapped_type, value)) return NULL;
    AstType *t = ds_clone_type(c, w->type);
    t->as.named.generic_args = ARENA_ALLOC_N(c->arena, AstType *, b.count);
    t->as.named.generic_arg_count = b.count;
    for (uint32_t i = 0; i < b.count; i++) {
        if (!b.types[i]) return NULL;
        t->as.named.generic_args[i] = ds_clone_type(c, b.types[i]);
    }
    return t;
}

static DsWalk find_opaque(void *ctx, AstType **slot, const DsScope *scope) {
    (void)ctx;
    (void)scope;
    return (*slot)->kind == TYPE_OPAQUE ? DS_STOP : DS_GO;
}

/* False if the visitor stops at some part of the type. (ds_type_expr would make a name of `T`, and no type.) */
static bool walk_type_only(DsCtx *c, const DsVisitor *v, const AstType *t) {
    if (!t) return true;
    AstExpr *e = ds_expr(c, EXPR_TYPE, t->loc);
    e->as.type_expr.type = ds_clone_type(c, t);
    return ds_walk_expr(v, &e, NULL);
}

static bool has_opaque(DsCtx *c, const AstType *t) {
    DsVisitor v = { .type = find_opaque };
    return !walk_type_only(c, &v, t);
}

/* ---- The type of a property without annotation ---- */

static const AstDecl *wrapping_init(const DsWrapper *w, uint32_t extra_args) {
    for (uint32_t i = 0; w->decl && i < w->decl->as.type_decl.member_count; i++) {
        const AstDecl *m = w->decl->as.type_decl.members[i];
        if (m->kind != DECL_INIT || m->as.func_decl.param_count < 1 + extra_args) continue;
        const AstParam *first = &m->as.func_decl.params[0];
        StrView label = first->label.len ? first->label : first->name.name;
        if (sv_eq_cstr(label, "wrappedValue")) return m;
    }
    return NULL;
}

typedef struct Mention {
    const DsWrapper *w;
} Mention;

static DsWalk find_param(void *ctx, AstType **slot, const DsScope *scope) {
    (void)scope;
    const DsWrapper *w = ((const Mention *)ctx)->w;
    Bound b = { .w = w, .count = w->generic_param_count };
    uint32_t index;
    return names_param(&b, *slot, &index) ? DS_STOP : DS_GO;
}

/* Do the types of the arguments after `wrappedValue:` have a say in the generic parameters? */
static bool args_decide(DsCtx *c, const Level *l) {
    if (l->arg_count == 0) return false;
    for (uint32_t i = 0; l->w->decl && i < l->w->decl->as.type_decl.member_count; i++) {
        const AstDecl *m = l->w->decl->as.type_decl.members[i];
        if (m->kind != DECL_INIT) continue;
        if (m->as.func_decl.generics.param_count > 0 || m->as.func_decl.where_clause.req_count > 0) return true;
        for (uint32_t j = 1; j < m->as.func_decl.param_count; j++) {
            Mention mention = { l->w };
            DsVisitor v = { .ctx = &mention, .type = find_param };
            if (!walk_type_only(c, &v, m->as.func_decl.params[j].type)) return true;
        }
    }
    return wrapping_init(l->w, l->arg_count) == NULL;
}

/* Only number literals and operators between them, as in `0...10`; with a point only if `floats`. */
static DsWalk find_other_than_numbers(void *ctx, AstExpr **slot, const DsScope *scope) {
    (void)scope;
    switch ((*slot)->kind) {
        case EXPR_INT: case EXPR_BINARY: case EXPR_PREFIX: case EXPR_TUPLE: return DS_GO;
        case EXPR_FLOAT: return *(const bool *)ctx ? DS_GO : DS_STOP;
        default: return DS_STOP;
    }
}

static bool only_numbers(const Level *l, bool floats) {
    DsVisitor v = { .ctx = &floats, .expr = find_other_than_numbers };
    for (uint32_t i = 0; i < l->arg_count; i++) {
        if (!ds_walk_expr(&v, &l->args[i].value, NULL)) return false;
    }
    return true;
}

static const AstExpr *without_sign(const AstExpr *e) {
    bool signed_literal = e->kind == EXPR_PREFIX && sv_eq_cstr(e->as.op_expr.op, "-") && e->as.op_expr.rhs;
    return signed_literal ? e->as.op_expr.rhs : e;
}

static bool is_literal(const AstExpr *e) {
    switch (without_sign(e)->kind) {
        case EXPR_INT: case EXPR_FLOAT: case EXPR_STRING: case EXPR_STRING_INTERP: case EXPR_REGEX: case EXPR_BOOL:
        case EXPR_NIL: case EXPR_ARRAY: case EXPR_DICT: case EXPR_TUPLE:
            return true;
        default: return false;
    }
}

/* A constraint can give a literal another type than it has alone. True if the usual type satisfies it. */
static bool literal_satisfies(const AstExpr *literal, const AstType *constraint) {
    static const char *const k_all[] = { "Equatable", "Hashable", "Codable", "Encodable", "Decodable", "Sendable",
                                         "CustomStringConvertible", "LosslessStringConvertible", "Copyable", NULL };
    static const char *const k_ordered[] = { "Comparable", NULL };
    static const char *const k_number[] = { "Numeric", "SignedNumeric", "AdditiveArithmetic", "Strideable", NULL };
    static const char *const k_int[] = { "BinaryInteger", "FixedWidthInteger", "SignedInteger",
                                         "ExpressibleByIntegerLiteral", NULL };
    static const char *const k_float[] = { "FloatingPoint", "BinaryFloatingPoint", "ExpressibleByFloatLiteral", NULL };
    if (constraint->kind == TYPE_COMPOSITION) {
        for (uint32_t i = 0; i < constraint->as.comp.type_count; i++) {
            if (!literal_satisfies(literal, constraint->as.comp.types[i])) return false;
        }
        return true;
    }
    if (constraint->kind == TYPE_ANY) return true;
    if (constraint->kind != TYPE_NAMED || constraint->as.named.base) return false;
    StrView n = constraint->as.named.name.name;
    AstExprKind k = without_sign(literal)->kind;
    bool is_int = k == EXPR_INT, is_float = k == EXPR_FLOAT, is_string = k == EXPR_STRING || k == EXPR_STRING_INTERP;
    if (!is_int && !is_float && !is_string && k != EXPR_BOOL) return false;
    if (sv_among(n, k_all)) return true;
    if (k != EXPR_BOOL && sv_among(n, k_ordered)) return true;
    if ((is_int || is_float) && sv_among(n, k_number)) return true;
    return (is_int && sv_among(n, k_int)) || (is_float && sv_among(n, k_float));
}

static bool constraints_allow(const DsWrapper *w, const AstExpr *literal) {
    if (!w->decl || w->decl->as.type_decl.where_clause.req_count > 0) return false;
    const AstGenericClause *g = &w->decl->as.type_decl.generics;
    for (uint32_t i = 0; i < g->param_count; i++) {
        if (g->params[i].constraint && !literal_satisfies(literal, g->params[i].constraint)) return false;
    }
    return true;
}

static bool empty_collection_init(const AstExpr *e) {
    if (e->kind != EXPR_CALL || e->as.call.arg_count || e->as.call.trailer_count) return false;
    const AstExpr *callee = e->as.call.callee;
    return callee->kind == EXPR_ARRAY || callee->kind == EXPR_DICT;
}

/* The type of `x` from its first value, NULL if the declaration does not settle it. */
static AstType *type_of_value(Pass *p, const Level *l, const AstExpr *value) {
    const DsFacts *f = p->c->facts;
    AstType *t = f->expr_type ? f->expr_type(f->ctx, value) : NULL;
    if (!t) return NULL;
    /* A constructor such as [T]() spells out the element type independently of the wrapper arguments. */
    if (!empty_collection_init(value) && args_decide(p->c, l)) {
        AstExprKind k = without_sign(value)->kind;
        if (k != EXPR_INT && k != EXPR_FLOAT) return NULL;
        if (!only_numbers(l, k == EXPR_FLOAT)) return NULL;
    }
    /* `init(wrappedValue: T?)` around `3` has the T Int, and `x` is an Int? then. */
    if (is_literal(value) && !constraints_allow(l->w, value)) return NULL;
    AstType *around = type_around(p->c, l->w, t);
    return around ? type_in(p->c, l->w, around, l->w->wrapped_type) : NULL;
}

/* Fills in the types of all levels and of the value. */
static bool find_types(Pass *p, Wrap *w, AstType *written) {
    DsCtx *c = p->c;
    const DsFacts *f = c->facts;
    const Level *inner = &w->levels[w->depth - 1];
    AstType *value = written;
    if (!value && is_spelled_in_full(inner->w)) value = type_in(c, inner->w, inner->w->type, inner->w->wrapped_type);
    if (!value && w->value) value = type_of_value(p, inner, w->value);
    if (value) {
        AstType *t = value;
        for (uint32_t i = w->depth; t && i-- > 0;) t = w->levels[i].type = type_around(c, w->levels[i].w, t);
        w->value_type = value;
        if (t) return true;
    }
    AstType *storage = f->storage_type && w->decl ? f->storage_type(f->ctx, w->decl) : NULL;
    for (uint32_t i = 0; storage && i < w->depth; i++) {
        w->levels[i].type = storage;
        storage = type_in(c, w->levels[i].w, storage, w->levels[i].w->wrapped_type);
    }
    if (storage) {
        w->value_type = value ? value : storage;
        return true;
    }
    if (f->infers_types && w->start != START_NONE && w->where != IN_PARAM) {
        for (uint32_t i = 0; i < w->depth; i++) w->levels[i].type = ds_clone_type(c, w->levels[i].w->type);
        w->value_type = NULL;
        w->infers = true;
        return true;
    }
    return refuse_named(p, w->loc, "the type of the wrapped property '", w->name.name, "' is not known");
}

/* ---- Taking a declaration apart ---- */

static bool find_start(Pass *p, Wrap *w, AstType *written, AstExpr *value) {
    bool all_wrap = true, all_take = true, inner_args = false, any_args = false;
    for (uint32_t i = 0; i < w->depth; i++) {
        all_wrap &= w->levels[i].w->has_init_wrapped_only;
        all_take &= w->levels[i].w->has_init_wrapped || w->levels[i].w->takes_wrapped;
        any_args |= w->levels[i].attr->has_args;
        inner_args |= i > 0 && w->levels[i].attr->has_args;
    }
    if (value) {
        if (!all_take) return refuse(p, w->loc, "a wrapper without init(wrappedValue:) is given a value");
        w->start = START_VALUE;
        w->value = value;
        while (value->kind == EXPR_TUPLE && value->as.tuple.elem_count == 1) value = value->as.tuple.elems[0].value;
        if (value->kind == EXPR_CLOSURE) value->as.closure.fills_wrapper = true;
    } else if (w->levels[0].attr->has_args) {
        w->start = START_ARGS;
    } else if (inner_args) {
        return refuse(p, w->loc, "only the inner one of several wrappers has arguments, and there is no value");
    } else if (w->levels[0].w->has_init_empty) {
        w->start = START_DEFAULT;
    } else if (is_optional_sugar(written) && all_wrap && !any_args) {
        w->start = START_VALUE;
        w->value = ds_nil(p->c, w->loc);
    }
    return true;
}

static bool find_actors(Pass *p, Wrap *w) {
    for (uint32_t i = 0; i < w->depth; i++) {
        const DsWrapper *u = w->levels[i].w;
        DsWrapperActor type = u->type_actor, value = u->wrapped_actor, projected = u->projected_actor;
        if (u->decl) {
            type = actor_on(p, u->decl);
            value = actor_on(p, member_var(u->decl, "wrappedValue"));
            projected = actor_on(p, member_var(u->decl, "projectedValue"));
        }
        if (!type.attr && !value.attr && !projected.attr) continue;
        if (w->depth > 1) return refuse(p, w->loc, "several wrappers, one of them isolated to a global actor");
        w->type_actor = type;
        w->value_actor = value.attr ? value : type;
        w->projected_actor = projected.attr ? projected : type;
    }
    return true;
}

/* The wrappers among the attributes, outermost first; the others go to w->others. */
static bool find_levels(Pass *p, Wrap *w, const AstAttrList *attrs, uint32_t count) {
    w->levels = ARENA_ALLOC_N(p->c->arena, Level, count);
    AstAttr *others = attrs->count > count ? ARENA_ALLOC_N(p->c->arena, AstAttr, attrs->count - count) : NULL;
    w->others = (AstAttrList){ others, 0 };
    for (uint32_t i = 0; i < attrs->count; i++) {
        const DsWrapper *u;
        if (classify(p, &attrs->items[i], &u) != ATTR_WRAPPER) {
            others[w->others.count++] = attrs->items[i];
            continue;
        }
        Level *l = &w->levels[w->depth++];
        l->w = u;
        l->attr = &attrs->items[i];
        if (!u->type || u->type->kind != TYPE_NAMED || !has_known_params(u)) {
            return refuse_named(p, l->attr->loc, "the generic parameters of ", l->attr->name, " are not known");
        }
        if (!ds_parse_attr_args(p->c, l->attr, &l->args, &l->arg_count)) {
            return refuse_named(p, l->attr->loc, "the arguments of ", l->attr->name, " cannot be read alone");
        }
    }
    return true;
}

static bool check_wrapped_decl(Pass *p, const AstDecl *d, Where where) {
    const uint64_t access = MOD_PUBLIC | MOD_PRIVATE | MOD_FILEPRIVATE | MOD_INTERNAL | MOD_PACKAGE | MOD_OPEN |
                            MOD_PRIVATE_SET | MOD_FILEPRIV_SET | MOD_INTERNAL_SET | MOD_PACKAGE_SET | MOD_PUBLIC_SET |
                            MOD_OPEN_SET;
    if (d->kind != DECL_VAR) return refuse(p, d->loc, "a property wrapper on a `let`");
    if (d->as.var_decl.binding_count != 1 || d->as.var_decl.bindings[0].pattern->kind != PAT_IDENT) {
        return refuse(p, d->loc, "a property wrapper on more than one variable");
    }
    if (is_computed(&d->as.var_decl.bindings[0])) return refuse(p, d->loc, "a property wrapper on a computed property");
    uint64_t allowed = (where == IN_LOCAL ? 0 : access | MOD_STATIC | MOD_FINAL | MOD_DYNAMIC) | MOD_NONISOLATED;
    if (d->mods & MOD_NONISOLATED) allowed |= MOD_UNSAFE;
    if (d->mods & ~allowed) return refuse(p, d->loc, "a modifier that a wrapped property cannot have here");
    return true;
}

static void set_names(DsCtx *c, Wrap *w, AstIdent name) {
    w->name = name;
    w->storage = joined(c, "_", name.name);
    w->projection = joined(c, "$", name.name);
}

/* The class or actor as its own members see it. */
static AstType *own_type(DsCtx *c, const AstDecl *type) {
    const AstGenericClause *g = &type->as.type_decl.generics;
    AstType **args = g->param_count ? ARENA_ALLOC_N(c->arena, AstType *, g->param_count) : NULL;
    for (uint32_t i = 0; i < g->param_count; i++) args[i] = ds_named_type(c, g->params[i].name.name, NULL, 0, type->loc);
    return ds_named_type(c, type->as.type_decl.name.name, args, g->param_count, type->loc);
}

static bool subscript_can_set(const DsWrapper *w) {
    for (uint32_t i = 0; w->decl && i < w->decl->as.type_decl.member_count; i++) {
        const AstDecl *m = w->decl->as.type_decl.members[i];
        if (m->kind != DECL_SUBSCRIPT || !is_static(m) || m->as.func_decl.param_count != 3) continue;
        if (!sv_eq_cstr(m->as.func_decl.params[1].label, "wrapped")) continue;
        for (uint32_t j = 0; j < m->as.func_decl.accessor_count; j++) {
            if (sv_eq_cstr(m->as.func_decl.accessors[j].kind, "set")) return true;
        }
        return false;
    }
    return true;
}

static bool find_owner(Pass *p, Wrap *w, const AstDecl *type) {
    const DsWrapper *u = w->levels[0].w;
    const bool reference = w->where == IN_CLASS || w->where == IN_ACTOR;
    if (!u->has_enclosing_self) {
        if (u->has_enclosing_self_projected && reference) {
            return refuse(p, w->loc, "a wrapper that takes the enclosing instance for its projection only");
        }
        return true;
    }
    if (!reference) return true;
    if (w->depth > 1) return refuse(p, w->loc, "a wrapper that takes the enclosing instance, around another one");
    if (u->has_setter && !subscript_can_set(u)) {
        return refuse(p, w->loc, "the enclosing-instance subscript of a wrapper cannot be set");
    }
    const AstGenericClause *g = &type->as.type_decl.generics;
    for (uint32_t i = 0; i < g->param_count; i++) {
        if (g->params[i].is_pack) return refuse(p, w->loc, "a key path to a class with a parameter pack");
    }
    if (declares_type(type, type->as.type_decl.name.name)) return refuse(p, w->loc, "a class with a member type of its name");
    w->owner = own_type(p->c, type);
    return true;
}

static bool check_observers(Pass *p, const AstPatternBinding *b);

/* Reads a wrapped variable, without changing anything. NULL after a refusal. */
static Wrap *read_wrapped(Pass *p, AstDecl *d, uint32_t wrapper_count, Where where, const AstDecl *type) {
    if (!check_wrapped_decl(p, d, where)) return NULL;
    AstPatternBinding *b = &d->as.var_decl.bindings[0];
    Wrap *w = ARENA_ALLOC(p->c->arena, Wrap);
    w->decl = d;
    w->loc = d->loc;
    w->where = where;
    set_names(p->c, w, b->pattern->as.ident);
    if (!find_levels(p, w, &d->attrs, wrapper_count)) return NULL;
    for (uint32_t i = 0; i < w->others.count; i++) {
        const DsWrapper *u;
        if (classify(p, &w->others.items[i], &u) != ATTR_BUILDER) continue;
        refuse(p, w->loc, "a result builder on a wrapped property");
        return NULL;
    }
    if (b->type && has_opaque(p->c, b->type)) {
        refuse(p, w->loc, "a wrapped property of an opaque type");
        return NULL;
    }
    if (p->c->facts->type_into_value) p->c->facts->type_into_value(p->c->facts->ctx, type, b);
    if (!check_observers(p, b) || !find_start(p, w, b->type, b->init) || !find_types(p, w, b->type)) return NULL;
    if (!find_actors(p, w) || !find_owner(p, w, type)) return NULL;
    return w;
}

/* ---- The parts of the result ---- */

/* The type of a property of the same type, whatever that is. */
static AstType *type_of_property(DsCtx *c, StrView name, SrcLoc loc) {
    AstType *t = ds_named_type(c, name, NULL, 0, loc);
    t->as.named.of_property = true;
    return t;
}

/* What reading and writing `wrappedValue` at some depth does to the storage. */
typedef struct Reach {
    bool get_mutates, can_set, set_mutates;
} Reach;

static Reach reach_step(Reach base, bool get_mutates, bool has_setter, bool set_keeps) {
    Reach r;
    r.get_mutates = get_mutates ? base.set_mutates : base.get_mutates;
    r.can_set = has_setter && (set_keeps || base.can_set);
    r.set_mutates = set_keeps ? base.get_mutates : base.set_mutates;
    return r;
}

static Reach storage_reach(const Wrap *w) {
    return (Reach){ false, w->where != IN_PARAM, true };
}

static Reach value_reach(const Wrap *w) {
    Reach r = storage_reach(w);
    for (uint32_t i = 0; i < w->depth; i++) {
        const DsWrapper *u = w->levels[i].w;
        r = reach_step(r, u->getter_mutating && !u->is_class, u->has_setter, u->is_class || u->setter_nonmutating);
    }
    return r;
}

static Reach projected_reach(const Wrap *w) {
    const DsWrapper *u = w->levels[0].w;
    return reach_step(storage_reach(w), u->projected_getter_mutating && !u->is_class, u->projected_has_setter,
                      u->is_class || u->projected_setter_nonmutating);
}

static AstExpr *storage_ref(DsCtx *c, const Wrap *w) {
    if (w->where == IN_LOCAL || w->where == IN_PARAM) return ds_ident(c, w->storage, w->loc);
    return ds_member_sv(c, ds_self(c, w->loc), w->storage, w->loc);
}

static AstExpr *key_path(DsCtx *c, const Wrap *w, StrView member) {
    AstExpr *e = ds_expr(c, EXPR_KEYPATH, w->loc);
    e->as.keypath.root_type = ds_clone_type(c, w->owner);
    e->as.keypath.path_raw = joined(c, ".", member);
    AstKeyPathComp *comp = ARENA_ALLOC(c->arena, AstKeyPathComp);
    comp->kind = KEYPATH_MEMBER;
    comp->loc = w->loc;
    comp->name = ds_id(member, w->loc);
    if (sv_eq(member, w->name.name)) comp->name.backticked = w->name.backticked;
    e->as.keypath.comps = comp;
    e->as.keypath.comp_count = 1;
    return e;
}

/* W<T>[_enclosingInstance: self, wrapped: \C.x, storage: \C._x] */
static AstExpr *through_owner(DsCtx *c, const Wrap *w, const char *what, StrView member) {
    AstExpr *e = ds_expr(c, EXPR_SUBSCRIPT, w->loc);
    AstCallArg *args = ARENA_ALLOC_N(c->arena, AstCallArg, 3);
    args[0] = (AstCallArg){ sv_from_cstr("_enclosingInstance"), ds_self(c, w->loc), w->loc };
    args[1] = (AstCallArg){ sv_from_cstr(what), key_path(c, w, member), w->loc };
    args[2] = (AstCallArg){ sv_from_cstr("storage"), key_path(c, w, w->storage), w->loc };
    if (w->infers) {
        e->as.call.callee = ds_expr(c, EXPR_TYPE, w->loc);
        e->as.call.callee->as.type_expr.type = type_of_property(c, w->storage, w->loc);
    } else {
        e->as.call.callee = ds_type_expr(c, ds_clone_type(c, w->levels[0].type), w->loc);
    }
    e->as.call.args = args;
    e->as.call.arg_count = 3;
    return e;
}

static AstExpr *value_ref(DsCtx *c, const Wrap *w) {
    if (w->owner) return through_owner(c, w, "wrapped", w->name.name);
    AstExpr *e = storage_ref(c, w);
    for (uint32_t i = 0; i < w->depth; i++) e = ds_member(c, e, "wrappedValue", w->loc);
    return e;
}

static AstExpr *projected_ref(DsCtx *c, const Wrap *w) {
    if (w->owner && w->levels[0].w->has_enclosing_self_projected) return through_owner(c, w, "projected", w->projection);
    return ds_member(c, storage_ref(c, w), "projectedValue", w->loc);
}

static AstExpr *call_type(DsCtx *c, const Level *l, AstExpr *value, SrcLoc loc) {
    AstExpr *e = ds_expr(c, EXPR_CALL, loc);
    uint32_t count = l->arg_count + (value ? 1 : 0), n = 0;
    AstCallArg *args = count ? ARENA_ALLOC_N(c->arena, AstCallArg, count) : NULL;
    if (value) args[n++] = (AstCallArg){ sv_from_cstr("wrappedValue"), value, value->loc };
    for (uint32_t i = 0; i < l->arg_count; i++) {
        args[n] = l->args[i];
        args[n++].value = ds_clone_expr(c, l->args[i].value);
    }
    e->as.call.callee = ds_type_expr(c, ds_clone_type(c, l->type), loc);
    e->as.call.args = args;
    e->as.call.arg_count = count;
    return e;
}

/* The storage made from a value of `x`: A<B<T>>(wrappedValue: B<T>(wrappedValue: value)). */
static AstExpr *wrapped_value(DsCtx *c, const Wrap *w, AstExpr *value, SrcLoc loc) {
    for (uint32_t i = w->depth; i-- > 0;) value = call_type(c, &w->levels[i], value, loc);
    return value;
}

/* `if`/`switch`/`do` cannot stand directly as a call argument; bind it first inside an expression block. */
static AstExpr *wrapped_statement(DsCtx *c, const Wrap *w, AstExpr *value) {
    StrView name = ds_fresh(c, "value");
    AstStmt **body = ARENA_ALLOC_N(c->arena, AstStmt *, 2);
    body[0] = ds_decl_stmt(c, ds_var(c, false, name, ds_clone_type(c, w->value_type), value, w->loc));
    body[1] = ds_expr_stmt(c, wrapped_value(c, w, ds_ident(c, name, w->loc), w->loc));
    AstStmt *block = ds_stmt(c, STMT_DO, w->loc);
    block->as.do_stmt.body = body;
    block->as.do_stmt.body_count = 2;
    AstExpr *expr = ds_expr(c, EXPR_DO, w->loc);
    expr->as.stmt_expr.stmt = block;
    return expr;
}

/* What the declaration itself gives the storage, NULL if nothing. */
static AstExpr *first_storage(DsCtx *c, const Wrap *w) {
    switch (w->start) {
        case START_NONE: return NULL;
        case START_VALUE: {
            AstExpr *v = ds_clone_expr(c, w->value);
            return is_statement_expr(v) ? wrapped_statement(c, w, v) : wrapped_value(c, w, v, w->loc);
        }
        case START_ARGS: case START_DEFAULT: return call_type(c, &w->levels[0], NULL, w->loc);
    }
    return NULL;
}

static AstAccessor make_accessor(const char *kind, uint64_t mods, AstStmt **body, uint32_t count) {
    AstAccessor a = { .kind = sv_from_cstr(kind), .mods = mods, .body = body, .body_count = count, .has_body = true };
    return a;
}

static AstStmt **one_stmt(DsCtx *c, AstStmt *s) {
    AstStmt **body = ARENA_ALLOC(c->arena, AstStmt *);
    *body = s;
    return body;
}

static AstStmt *yield_stmt(DsCtx *c, AstExpr *place, SrcLoc loc) {
    AstExpr *ref = ds_expr(c, EXPR_INOUT, loc);
    ref->as.unary.inner = place;
    return ds_expr_stmt(c, ds_call1(c, ds_ident(c, sv_from_cstr("yield"), loc), NULL, ref, loc));
}

/* ---- Observers of a wrapped property ---- */

static AstExpr *string_literal(DsCtx *c, StrView text, SrcLoc loc);

static bool check_observers(Pass *p, const AstPatternBinding *b) {
    for (uint32_t i = 0; i < b->accessor_count; i++) {
        const AstAccessor *a = &b->accessors[i];
        SrcLoc loc = b->pattern->loc;
        if (a->attrs.count > 0) return refuse(p, loc, "an observer of a wrapped property has attributes");
        if (a->is_async || a->is_throws || (a->mods & ~(MOD_MUTATING | MOD_NONMUTATING))) {
            return refuse(p, loc, "an unusual observer of a wrapped property");
        }
    }
    return true;
}

typedef struct ReplaceFnCtx {
    DsCtx *c;
    StrView name;
    const DsVisitor *v;
} ReplaceFnCtx;

static DsWalk replace_function_name(void *ctx, AstExpr **slot, const DsScope *scope) {
    for (const DsScope *s = scope; s; s = s->parent) {
        if (s->accessor) return DS_GO;
    }
    if ((*slot)->kind == EXPR_POUND_EXPR && sv_eq_cstr((*slot)->as.pound.name, "#function")) {
        ReplaceFnCtx *rc = (ReplaceFnCtx *)ctx;
        *slot = string_literal(rc->c, rc->name, (*slot)->loc);
    }
    return DS_GO;
}

static DsWalk skip_own_function_name(void *ctx, AstDecl **slot, const DsScope *scope) {
    (void)scope;
    AstDecl *d = *slot;
    if (is_type_kind(d->kind) || d->kind == DECL_INIT || d->kind == DECL_SUBSCRIPT || d->kind == DECL_DEINIT) {
        return DS_SKIP;
    }
    if (d->kind == DECL_FUNC) {
        /* Default arguments evaluate at the call site; skip the body, which has its own #function. */
        ReplaceFnCtx *rc = (ReplaceFnCtx *)ctx;
        for (uint32_t i = 0; i < d->as.func_decl.param_count; i++) {
            ds_walk_expr(rc->v, &d->as.func_decl.params[i].default_val, NULL);
        }
        return DS_SKIP;
    }
    return DS_GO;
}

static DsWalk find_old_value(void *ctx, AstExpr **slot, const DsScope *scope) {
    (void)ctx;
    (void)scope;
    return (*slot)->kind == EXPR_IDENT && sv_eq_cstr((*slot)->as.ident.name, "oldValue") ? DS_STOP : DS_GO;
}

static DsWalk find_return(void *ctx, AstStmt **slot, const DsScope *scope) {
    (void)ctx;
    (void)scope;
    return (*slot)->kind == STMT_RETURN ? DS_STOP : DS_GO;
}

static DsWalk skip_closures(void *ctx, AstExpr **slot, const DsScope *scope) {
    (void)ctx;
    (void)scope;
    return (*slot)->kind == EXPR_CLOSURE ? DS_SKIP : DS_GO;
}

static DsWalk skip_functions(void *ctx, AstDecl **slot, const DsScope *scope) {
    (void)ctx;
    (void)scope;
    bool has_own_returns = is_type_kind((*slot)->kind) || (*slot)->kind == DECL_FUNC;
    return has_own_returns ? DS_SKIP : DS_GO;
}

static bool stmts_return(AstStmt **body, uint32_t count) {
    DsVisitor v = { .stmt = find_return, .expr = skip_closures, .decl = skip_functions };
    for (uint32_t i = 0; i < count; i++) {
        if (!ds_walk_stmt(&v, &body[i], NULL)) return true;
    }
    return false;
}

/* didSet reads the old value first, but only if it says so. */
static bool wants_old_value(const AstAccessor *a) {
    if (a->param_name.name.len > 0) return true;
    DsVisitor v = { .expr = find_old_value };
    for (uint32_t i = 0; i < a->body_count; i++) {
        if (!ds_walk_stmt(&v, &a->body[i], NULL)) return true;
    }
    return false;
}

/* The body of an observer in place: in a block of its own, or in a local function if it can return early. */
static void add_observer(DsCtx *c, DsVec *out, const AstAccessor *a, const char *usual_name, AstExpr *param,
                         const Wrap *w) {
    AstIdent name = a->param_name.name.len > 0 ? a->param_name : ds_id(sv_from_cstr(usual_name), w->loc);
    if (!stmts_return(a->body, a->body_count)) {
        DsVec body = {0};
        if (param) {
            AstDecl *bind = ds_var(c, false, name.name, ds_clone_type(c, w->value_type), param, w->loc);
            bind->as.var_decl.bindings[0].pattern->as.ident.backticked = name.backticked;
            ds_push(c, &body, ds_decl_stmt(c, bind));
        }
        for (uint32_t i = 0; i < a->body_count; i++) ds_push(c, &body, a->body[i]);
        AstStmt *block = ds_stmt(c, STMT_DO, w->loc);
        block->as.do_stmt.body = (AstStmt **)body.items;
        block->as.do_stmt.body_count = body.count;
        ds_push(c, out, block);
        return;
    }
    /* Inside a local function, #function would name the synthetic function instead of the property. */
    ReplaceFnCtx rc = { .c = c, .name = w->name.name };
    DsVisitor fn_v = { .ctx = &rc, .expr = replace_function_name, .decl = skip_own_function_name };
    rc.v = &fn_v;
    for (uint32_t i = 0; i < a->body_count; i++) ds_walk_stmt(&fn_v, &a->body[i], NULL);
    AstDecl *f = ARENA_ALLOC(c->arena, AstDecl);
    f->kind = DECL_FUNC;
    f->loc = w->loc;
    f->as.func_decl.name = ds_id(ds_fresh(c, usual_name), w->loc);
    f->as.func_decl.body = a->body;
    f->as.func_decl.body_count = a->body_count;
    f->as.func_decl.body_end = a->body_end;
    f->as.func_decl.has_body = true;
    if (param) {
        AstParam *q = ARENA_ALLOC(c->arena, AstParam);
        q->label = sv_from_cstr("_");
        q->name = name;
        q->type = ds_clone_type(c, w->value_type);
        if (!q->type) q->type = type_of_property(c, w->name.name, w->loc);
        if (q->type->kind == TYPE_IUO) q->type->kind = TYPE_OPTIONAL;
        f->as.func_decl.params = q;
        f->as.func_decl.param_count = 1;
    }
    ds_push(c, out, ds_decl_stmt(c, f));
    AstExpr *callee = ds_ident(c, f->as.func_decl.name.name, w->loc);
    AstExpr *call = param ? ds_call1(c, callee, NULL, param, w->loc) : ds_call(c, callee, NULL, NULL, 0, w->loc);
    ds_push(c, out, ds_expr_stmt(c, call));
}

/* Order of the reference compiler: read the old value, willSet, set, didSet. */
static AstAccessor observed_setter(DsCtx *c, const Wrap *w, const AstPatternBinding *b, uint64_t mods) {
    const AstAccessor *will = NULL, *did = NULL;
    for (uint32_t i = 0; i < b->accessor_count; i++) {
        if (sv_eq_cstr(b->accessors[i].kind, "willSet")) will = &b->accessors[i];
        else did = &b->accessors[i];
    }
    DsVec body = {0};
    AstIdent value = ds_id(ds_fresh(c, "value"), w->loc), old = { .loc = w->loc };
    if (did && wants_old_value(did)) {
        old.name = ds_fresh(c, "old");
        AstDecl *keep = ds_var(c, false, old.name, ds_clone_type(c, w->value_type), value_ref(c, w), w->loc);
        ds_push(c, &body, ds_decl_stmt(c, keep));
    }
    if (will) add_observer(c, &body, will, "newValue", ds_ident(c, value.name, w->loc), w);
    ds_push(c, &body, ds_expr_stmt(c, ds_assign(c, value_ref(c, w), ds_ident(c, value.name, w->loc), w->loc)));
    if (did) add_observer(c, &body, did, "oldValue", old.name.len ? ds_ident(c, old.name, w->loc) : NULL, w);
    AstAccessor a = make_accessor("set", mods, (AstStmt **)body.items, body.count);
    a.param_name = value;
    return a;
}

/* ---- Accessors ---- */

typedef struct Accessors {
    AstAccessor items[4];
    uint32_t count;
} Accessors;

/* `mutating` is what a getter is not and a setter is, where the difference exists. */
static uint64_t mutation_mods(const Wrap *w, bool is_setter, bool mutates) {
    if (w->where != IN_STRUCT) return 0;
    if (is_setter) return mutates ? 0 : MOD_NONMUTATING;
    return mutates ? MOD_MUTATING : 0;
}

static Accessors plain_accessors(DsCtx *c, const Wrap *w, Reach r, AstExpr *(*ref)(DsCtx *, const Wrap *), bool modify) {
    Accessors a = {0};
    AstStmt **get = one_stmt(c, ds_return(c, ref(c, w), w->loc));
    a.items[a.count++] = make_accessor("get", mutation_mods(w, false, r.get_mutates), get, 1);
    if (!r.can_set) return a;
    AstExpr *value = ds_ident(c, sv_from_cstr("newValue"), w->loc);
    AstStmt **set = one_stmt(c, ds_expr_stmt(c, ds_assign(c, ref(c, w), value, w->loc)));
    a.items[a.count++] = make_accessor("set", mutation_mods(w, true, r.set_mutates), set, 1);
    if (!modify) return a;
    /* Without it `x.append(1)` would copy the value, and a `_modify` of the wrapper would never be called. */
    AstStmt **yield = one_stmt(c, yield_stmt(c, ref(c, w), w->loc));
    bool mutates = r.set_mutates || r.get_mutates;
    a.items[a.count++] = make_accessor("_modify", mutation_mods(w, true, mutates), yield, 1);
    return a;
}

/* Can an initializer make the wrapper from a value? With arguments on the declaration and no value, or with a wrapper
 * that takes an autoclosure, the language has only the setter. */
static bool has_init_accessor(DsCtx *c, const Wrap *w, Reach r) {
    bool is_member = w->where == IN_STRUCT || w->where == IN_CLASS || w->where == IN_ACTOR;
    if (!is_member || w->only_setter || !r.can_set || w->start == START_ARGS) return false;
    if (w->value_type && w->value_type->kind == TYPE_IUO) return false; /* see value_type_of: it has no long name */
    if (w->start == START_VALUE && w->value && w->value->kind == EXPR_NIL && c->facts->nil_cmp_wrapped) {
        const Level *l = &w->levels[w->depth - 1];
        if (c->facts->nil_cmp_wrapped(c->facts->ctx, l->attr, l->args, l->arg_count)) return false;
    }
    for (uint32_t i = 0; i < w->depth; i++) {
        if (!w->levels[i].w->has_init_wrapped || w->levels[i].w->init_wrapped_autoclosure) return false;
        if (!w->levels[i].attr->has_args && !w->levels[i].w->has_init_wrapped_only) return false;
    }
    return true;
}

/* `var x: T?` with an init accessor would start with nil, which makes a wrapper. The long name of the type has no
 * such rule. */
static AstType *value_type_of(DsCtx *c, const Wrap *w, bool init_accessor) {
    AstType *t = ds_clone_type(c, w->value_type);
    if (!init_accessor || !t || t->kind != TYPE_OPTIONAL) return t;
    AstType **args = ARENA_ALLOC(c->arena, AstType *);
    *args = t->as.unary.inner;
    return ds_named_type(c, sv_from_cstr("Optional"), args, 1, t->loc);
}

/* @storageRestrictions(initializes: _x) init(v) { self._x = W(wrappedValue: v) } */
static void add_init_accessor(DsCtx *c, const Wrap *w, Accessors *a) {
    StrView param = ds_fresh(c, "initial");
    AstExpr *value = wrapped_value(c, w, ds_ident(c, param, w->loc), w->loc);
    AstStmt **body = one_stmt(c, assign_initial(c, storage_ref(c, w), value, w->loc));
    a->items[a->count] = ds_init_accessor(c, w->storage, param, body, 1, w->loc);
    a->items[a->count++].of_wrapper = true;
}

static void set_accessors(DsCtx *c, AstPatternBinding *b, const Accessors *a) {
    b->accessors = ARENA_ALLOC_N(c->arena, AstAccessor, a->count);
    memcpy(b->accessors, a->items, sizeof(AstAccessor) * a->count);
    b->accessor_count = a->count;
    b->has_accessor_block = true;
}

static bool is_objc_dynamic(const Wrap *w) {
    if (!w->decl || !(w->decl->mods & MOD_DYNAMIC)) return false;
    for (uint32_t i = 0; i < w->others.count; i++) {
        if (sv_eq_cstr(bare_attr_name(&w->others.items[i]), "objc")) return true;
    }
    return false;
}

static Accessors value_accessors(DsCtx *c, const Wrap *w, const AstPatternBinding *b) {
    Reach r = value_reach(w);
    bool in_place = w->where != IN_LOCAL && w->where != IN_PARAM && !is_objc_dynamic(w);
    Accessors a;
    if (!b || b->accessor_count == 0) a = plain_accessors(c, w, r, value_ref, in_place);
    else {
        a = plain_accessors(c, w, r, value_ref, false);
        bool mutates = r.set_mutates;
        for (uint32_t i = 0; i < b->accessor_count; i++) mutates |= (b->accessors[i].mods & MOD_MUTATING) != 0;
        if (a.count == 2) a.items[1] = observed_setter(c, w, b, mutation_mods(w, true, mutates));
    }
    for (uint32_t i = 0; i < a.count; i++) a.items[i].of_wrapper = true;
    return a;
}

static AstDecl *make_storage(DsCtx *c, const Wrap *w) {
    AstExpr *init = w->drop_start && !w->infers && !w->keep_moved ? NULL : first_storage(c, w);
    AstType *type = w->infers ? NULL : ds_clone_type(c, w->levels[0].type);
    const SrcLoc at = w->name.loc.line ? w->name.loc : w->loc;
    AstDecl *d = ds_var(c, w->where != IN_PARAM, w->storage, type, init, at);
    d->as.var_decl.bindings[0].init_is_moved = w->drop_start && (w->infers || w->keep_moved);
    if (w->where != IN_LOCAL && w->where != IN_PARAM) {
        d->mods = MOD_PRIVATE | (w->decl->mods & MOD_STATIC);
        if (w->where == IN_CLASS) d->mods |= MOD_FINAL;
        /* The property's own accessors read and write its storage directly, even when the property is nonisolated. */
        if ((w->decl->mods & MOD_NONISOLATED) && !w->type_actor.attr) d->mods |= MOD_NONISOLATED | MOD_UNSAFE;
    }
    if (w->type_actor.attr && d->mods) add_actor(c, &d->attrs, w->type_actor);
    return d;
}

/* `$x`, or NULL if the wrapper has no projection. */
static AstDecl *make_projection(Pass *p, const Wrap *w, bool *ok) {
    const DsWrapper *u = w->levels[0].w;
    *ok = true;
    if (!u->has_projected) return NULL;
    AstType *t = type_in(p->c, u, w->levels[0].type, u->projected_type);
    if (w->infers) t = NULL;
    else if (!t || has_opaque(p->c, t)) {
        *ok = refuse_named(p, w->loc, "the type of the projection of '", w->name.name, "' is not known");
        return NULL;
    }
    Reach r = projected_reach(w);
    Accessors a = plain_accessors(p->c, w, r, projected_ref, false);
    AstDecl *d = ds_var(p->c, true, w->projection, t, NULL, w->loc);
    if (w->decl) {
        const uint64_t set_access = MOD_PRIVATE_SET | MOD_FILEPRIV_SET | MOD_INTERNAL_SET | MOD_PACKAGE_SET |
                                    MOD_PUBLIC_SET | MOD_OPEN_SET;
        d->mods = w->decl->mods & ~(MOD_DYNAMIC | MOD_NONISOLATED | MOD_UNSAFE);
        /* Access of a setter that there is not says nothing. */
        if (!r.can_set) d->mods &= ~set_access;
        if (w->projected_actor.attr && w->where != IN_LOCAL) add_actor(p->c, &d->attrs, w->projected_actor);
    }
    set_accessors(p->c, &d->as.var_decl.bindings[0], &a);
    return d;
}

/* Puts the storage, `x` and `$x` into `out`. The declaration of `x` stays the same node. */
static bool rewrite_wrapped(Pass *p, Wrap *w, DsVec *out) {
    DsCtx *c = p->c;
    Reach r = value_reach(w);
    const uint64_t set_access = MOD_PRIVATE_SET | MOD_FILEPRIV_SET | MOD_INTERNAL_SET | MOD_PACKAGE_SET |
                                MOD_PUBLIC_SET | MOD_OPEN_SET;
    AstPatternBinding *b = &w->decl->as.var_decl.bindings[0];
    if (!r.can_set && ((w->decl->mods & set_access) || b->accessor_count > 0)) {
        return refuse(p, w->loc, "a wrapped property that cannot be set has observers or the access of a setter");
    }
    bool ok;
    AstDecl *projection = make_projection(p, w, &ok);
    if (!ok) return false;
    AstDecl *storage = make_storage(c, w);
    Accessors a = value_accessors(c, w, b);
    bool init_accessor = has_init_accessor(c, w, r);
    if (init_accessor) add_init_accessor(c, w, &a);
    set_accessors(c, b, &a);
    b->init = NULL;
    b->type = value_type_of(c, w, init_accessor);
    w->decl->attrs = w->others;
    bool is_local = w->where == IN_LOCAL;
    if (w->value_actor.attr && !is_local && !actor_among(p, &w->others) && !(w->decl->mods & MOD_NONISOLATED)) {
        add_actor(c, &w->decl->attrs, w->value_actor);
    }
    ds_push(c, out, storage);
    ds_push(c, out, w->decl);
    if (projection) ds_push(c, out, projection);
    c->rewrites++;
    return true;
}

/* ==== The first value of a local variable ====
 *
 * With `@W var x: T` in a body, `x = v` makes the wrapper as long as there is none, and goes through the setter from then
 * on. It must be so on every path, which is what the reference compiler asks too, so this follows the control flow. */

typedef struct Flow {
    bool dead;              /* no path leads here */
    bool unsure;            /* on some path the last call may never return, so it may be initialized */
    bool open_call;         /* the last statement was a call of something unknown */
    bool set;               /* initialized on every path */
    bool maybe;             /* initialized on some path */
} Flow;

typedef enum FrameKind { FRAME_LOOP, FRAME_SWITCH, FRAME_BLOCK, FRAME_CATCH } FrameKind;

typedef struct Frame {
    struct Frame *up;
    FrameKind kind;
    StrView label;
    Flow left, next, thrown; /* where break, continue and throw go */
} Frame;

typedef struct Init {
    Pass *p;
    const Wrap *wrap;
    DsVec hidden;           /* AstIdent: names of declarations further in */
    Frame *frames;
    bool failed;
} Init;

static bool fail_init(Init *in, SrcLoc loc, const char *why) {
    if (!in->failed) refuse(in->p, loc, why);
    in->failed = true;
    return false;
}

static Flow dead_flow(void) {
    Flow f = { .dead = true };
    return f;
}

/* Both paths lead on from here. */
static Flow meet(const Flow *a, const Flow *b) {
    if (a->dead) return *b;
    if (b->dead) return *a;
    Flow r = { .set = a->set && b->set, .maybe = a->maybe || b->maybe, .open_call = a->open_call || b->open_call };
    r.unsure = a->unsure || b->unsure || (b->set && !a->set && a->open_call) || (a->set && !b->set && b->open_call);
    return r;
}

static void now_set(Flow *f) {
    if (!f->dead) f->set = f->maybe = true;
}

static void hide(Init *in, AstIdent name) {
    AstIdent *copy = ARENA_ALLOC(in->p->c->arena, AstIdent);
    *copy = name;
    ds_push(in->p->c, &in->hidden, copy);
}

static bool is_hidden(const Init *in, StrView name) {
    for (uint32_t i = 0; i < in->hidden.count; i++) {
        if (sv_eq(((const AstIdent *)in->hidden.items[i])->name, name)) return true;
    }
    return false;
}

static void hide_pattern(Init *in, const AstPattern *pat) {
    if (!pat) return;
    switch (pat->kind) {
        case PAT_IDENT: hide(in, pat->as.ident); return;
        case PAT_VALUE_BINDING: hide_pattern(in, pat->as.binding.inner); return;
        case PAT_TUPLE:
            for (uint32_t i = 0; i < pat->as.tuple.elem_count; i++) hide_pattern(in, pat->as.tuple.elems[i].pat);
            return;
        case PAT_ENUM_CASE: hide_pattern(in, pat->as.enum_case.sub_pat); return;
        case PAT_OPTIONAL: hide_pattern(in, pat->as.optional.inner); return;
        case PAT_IS: hide_pattern(in, pat->as.is_pat.sub); return;
        default: return;
    }
}

/* Is it the variable, or its storage? */
static bool is_target(const Init *in, const AstExpr *lhs, bool *is_storage) {
    if (lhs->kind != EXPR_IDENT || is_hidden(in, lhs->as.ident.name)) return false;
    *is_storage = sv_eq(in->wrap->storage, lhs->as.ident.name);
    return *is_storage || sv_eq(in->wrap->name.name, lhs->as.ident.name);
}

/* Control may leave for the nearest catch from here. */
static void may_throw(Init *in, const Flow *f) {
    for (Frame *fr = in->frames; fr; fr = fr->up) {
        if (fr->kind != FRAME_CATCH) continue;
        Flow here = *f;
        here.open_call = false;
        fr->thrown = meet(&fr->thrown, &here);
        return;
    }
}

typedef struct Look {
    Init *in;
    const Flow *f;
    bool assigns;
    SrcLoc assign_loc;
} Look;

static DsWalk look_at_expr(void *ctx, AstExpr **slot, const DsScope *scope) {
    (void)scope;
    Look *l = (Look *)ctx;
    AstExpr *e = *slot;
    if (e->kind == EXPR_CLOSURE) return DS_SKIP;
    if (e->kind == EXPR_TRY && e->as.try_expr.qualifier.len == 0) may_throw(l->in, l->f);
    if (e->kind == EXPR_ASSIGN) {
        bool is_storage;
        const AstExpr *lhs = e->as.op_expr.lhs;
        bool hits = is_target(l->in, lhs, &is_storage);
        for (uint32_t i = 0; lhs->kind == EXPR_TUPLE && i < lhs->as.tuple.elem_count; i++) {
            hits |= is_target(l->in, lhs->as.tuple.elems[i].value, &is_storage);
        }
        if (hits) l->assign_loc = e->loc;
        l->assigns |= hits;
    }
    return DS_GO;
}

static DsWalk look_at_stmt(void *ctx, AstStmt **slot, const DsScope *scope) {
    (void)scope;
    const Look *l = (const Look *)ctx;
    if ((*slot)->kind == STMT_THROW) may_throw(l->in, l->f);
    return DS_GO;
}

static Look look(Init *in, const Flow *f, AstExpr **slot) {
    Look l = { .in = in, .f = f };
    DsVisitor v = { .ctx = &l, .expr = look_at_expr, .stmt = look_at_stmt, .decl = skip_functions };
    if (*slot) ds_walk_expr(&v, slot, NULL);
    return l;
}

/* Evaluates an expression that is no assignment statement. */
static void eval(Init *in, AstExpr **slot, Flow *f) {
    if (!*slot || f->dead || in->failed) return;
    Look l = look(in, f, slot);
    if (l.assigns && !f->set) {
        fail_init(in, l.assign_loc, "an assignment inside an expression, before it is initialized");
        return;
    }
}

/* Could the storage have a value already? In a loop it may have one from the round before. */
static bool may_replace(const Init *in, const Flow *f) {
    for (const Frame *fr = in->frames; fr; fr = fr->up) {
        if (fr->kind == FRAME_LOOP) return true;
    }
    return f->maybe;
}

static bool replaces_unseen(Pass *p, const Wrap *w);

/* `x = v` as `_x = W(wrappedValue: v)`. */
static bool assign_storage(Init *in, AstStmt *s, AstExpr *assign) {
    DsCtx *c = in->p->c;
    const Wrap *w = in->wrap;
    SrcLoc loc = assign->loc;
    if (w->start == START_ARGS) return fail_init(in, loc, "a wrapper with arguments is given its value later");
    for (uint32_t i = 0; i < w->depth; i++) {
        if (!w->levels[i].w->has_init_wrapped) return fail_init(in, loc, "a wrapper without init(wrappedValue:) is assigned");
        if (!w->levels[i].attr->has_args && !w->levels[i].w->has_init_wrapped_only) {
            return fail_init(in, loc, "a wrapper without init(wrappedValue:) is assigned");
        }
        if (w->levels[i].w->init_wrapped_autoclosure) {
            return fail_init(in, loc, "a wrapper that takes an autoclosure is given its value later");
        }
    }
    AstExpr *value = assign->as.op_expr.rhs;
    AstExpr *place = ds_ident(c, w->storage, loc);
    if (!is_statement_expr(value)) {
        assign->as.op_expr.lhs = place;
        assign->as.op_expr.rhs = wrapped_value(c, w, value, loc);
        return true;
    }
    /* `if` as a value can be assigned but not be an argument. */
    StrView name = ds_fresh(c, "value");
    AstStmt **body = ARENA_ALLOC_N(c->arena, AstStmt *, 2);
    body[0] = ds_decl_stmt(c, ds_var(c, false, name, ds_clone_type(c, w->value_type), value, loc));
    body[1] = ds_expr_stmt(c, ds_assign(c, place, wrapped_value(c, w, ds_ident(c, name, loc), loc), loc));
    memset(&s->as, 0, sizeof(s->as));
    s->kind = STMT_DO;
    s->as.do_stmt.body = body;
    s->as.do_stmt.body_count = 2;
    return true;
}

static void run_tuple_assign(Init *in, const AstExpr *assign, Flow *f) {
    const AstExpr *lhs = assign->as.op_expr.lhs;
    bool full = f->set, is_storage;
    for (uint32_t i = 0; i < lhs->as.tuple.elem_count; i++) {
        const AstExpr *e = lhs->as.tuple.elems[i].value;
        if (e->kind == EXPR_TUPLE && !full) {
            fail_init(in, assign->loc, "an assignment to a nested tuple, before it is initialized");
            return;
        }
        if (!is_target(in, e, &is_storage)) continue;
        if (!is_storage && !full) {
            fail_init(in, assign->loc, "a wrapped variable is initialized as a part of a tuple");
            return;
        }
        now_set(f);
    }
}

static AstExpr *without_markers(AstExpr *e) {
    for (;;) {
        if (e->kind == EXPR_TRY) e = e->as.try_expr.expr;
        else if (e->kind == EXPR_AWAIT || e->kind == EXPR_UNSAFE) e = e->as.unary.inner;
        else return e;
    }
}

static void run_assign(Init *in, AstStmt *s, AstExpr *assign, Flow *f) {
    if (s->as.expr->kind == EXPR_TRY && s->as.expr->as.try_expr.qualifier.len == 0) may_throw(in, f);
    eval(in, &assign->as.op_expr.rhs, f);
    const AstExpr *lhs = assign->as.op_expr.lhs;
    if (in->failed || f->dead) return;
    if (lhs->kind == EXPR_TUPLE) {
        run_tuple_assign(in, assign, f);
        return;
    }
    bool is_storage;
    if (!is_target(in, lhs, &is_storage)) {
        eval(in, &assign->as.op_expr.lhs, f);
        return;
    }
    if (!is_storage && !f->set) {
        if (f->unsure) {
            fail_init(in, assign->loc, "whether a call returns decides what is initialized here");
            return;
        }
        /* The reference compiler destroys the old wrapper before it makes the new one, an assignment does it after. */
        if (may_replace(in, f) && !replaces_unseen(in->p, in->wrap)) {
            fail_init(in, assign->loc, "a first value replaces a wrapper, and in what order may be visible");
            return;
        }
        if (!assign_storage(in, s, assign)) return;
    }
    now_set(f);
}

/* 1: the call never returns. 0: it does. -1: not known. */
static int never_returns(const Init *in, const AstExpr *call) {
    static const char *const k_never[] = { "fatalError", "preconditionFailure", NULL };
    static const char *const k_return[] = { "print", "debugPrint", "dump", "assert", "precondition", "assertionFailure",
                                            NULL };
    const AstExpr *callee = call->as.call.callee;
    if (callee->kind == EXPR_SPECIALIZE) callee = callee->as.specialize.base;
    StrView name;
    if (callee->kind == EXPR_IDENT) name = callee->as.ident.name;
    else if (callee->kind == EXPR_MEMBER) name = callee->as.member.member.name;
    else return callee->kind == EXPR_TYPE ? 0 : -1;
    if (sv_eq_cstr(name, "init") || (name.len > 0 && name.ptr[0] >= 'A' && name.ptr[0] <= 'Z')) return 0;
    uint32_t never = 0, others = 0;
    for (uint32_t i = 0; i < in->p->funcs.count; i++) {
        const AstDecl *f = (const AstDecl *)in->p->funcs.items[i];
        if (!sv_eq(f->as.func_decl.name.name, name)) continue;
        const AstType *r = f->as.func_decl.ret_type;
        if (r && r->kind == TYPE_NAMED && sv_eq_cstr(r->as.named.name.name, "Never")) never++;
        else others++;
    }
    if (never + others > 0) return never == 0 ? 0 : others == 0 ? 1 : -1;
    if (callee->kind != EXPR_IDENT || is_hidden(in, name)) return -1;
    return sv_among(name, k_never) ? 1 : sv_among(name, k_return) ? 0 : -1;
}

static void run_stmts(Init *in, AstStmt **stmts, uint32_t count, Flow *f);
static void run_stmt(Init *in, AstStmt *s, Flow *f, StrView label);

/* A block with names of its own. */
static void run_block(Init *in, AstStmt **stmts, uint32_t count, Flow *f) {
    uint32_t mark = in->hidden.count;
    run_stmts(in, stmts, count, f);
    in->hidden.count = mark;
}

static void run_conditions(Init *in, AstCondition *conds, uint32_t count, Flow *f) {
    for (uint32_t i = 0; i < count; i++) {
        eval(in, &conds[i].expr, f);
        hide_pattern(in, conds[i].pattern);
    }
}

/* 1 or 0 for a condition that is `true` or `false`, else -1. */
static int constant_condition(const AstCondition *conds, uint32_t count) {
    if (count != 1 || conds[0].kind != COND_EXPR || !conds[0].expr || conds[0].expr->kind != EXPR_BOOL) return -1;
    return conds[0].expr->as.bool_val;
}

static void run_if(Init *in, AstStmt *s, Flow *f) {
    uint32_t mark = in->hidden.count;
    int constant = constant_condition(s->as.if_stmt.conds, s->as.if_stmt.cond_count);
    run_conditions(in, s->as.if_stmt.conds, s->as.if_stmt.cond_count, f);
    Flow yes = constant == 0 ? dead_flow() : *f;
    run_block(in, s->as.if_stmt.then_body, s->as.if_stmt.then_count, &yes);
    in->hidden.count = mark;
    Flow no = constant == 1 ? dead_flow() : *f;
    no.open_call = false;
    if (s->as.if_stmt.else_if) run_stmt(in, s->as.if_stmt.else_if, &no, sv_empty());
    else run_block(in, s->as.if_stmt.else_body, s->as.if_stmt.else_count, &no);
    *f = meet(&yes, &no);
}

static void run_guard(Init *in, AstStmt *s, Flow *f) {
    uint32_t mark = in->hidden.count;
    Flow no = *f;
    for (uint32_t i = 0; i < s->as.if_stmt.cond_count; i++) eval(in, &s->as.if_stmt.conds[i].expr, f);
    run_block(in, s->as.if_stmt.else_body, s->as.if_stmt.else_count, &no); /* the language makes sure that it ends */
    in->hidden.count = mark;
    for (uint32_t i = 0; i < s->as.if_stmt.cond_count; i++) hide_pattern(in, s->as.if_stmt.conds[i].pattern);
}

static Frame push_frame(Init *in, Frame *fr, FrameKind kind, StrView label) {
    *fr = (Frame){ .up = in->frames, .kind = kind, .label = label };
    fr->left = fr->next = fr->thrown = dead_flow();
    in->frames = fr;
    return *fr;
}

static void run_switch(Init *in, AstStmt *s, Flow *f, StrView label) {
    eval(in, &s->as.switch_stmt.subject, f);
    Flow after = dead_flow(), falling = dead_flow();
    Frame fr;
    push_frame(in, &fr, FRAME_SWITCH, label);
    for (uint32_t i = 0; i < s->as.switch_stmt.case_count && !in->failed; i++) {
        AstSwitchCase *sc = &s->as.switch_stmt.cases[i];
        if (sc->if_config_count > 0) {
            if (!f->set) fail_init(in, sc->loc, "a #if in a switch, before it is initialized");
            continue;
        }
        if (sc->directive) continue;
        uint32_t mark = in->hidden.count;
        Flow here = *f;
        for (uint32_t j = 0; j < sc->pattern_count; j++) {
            hide_pattern(in, sc->patterns[j]);
            eval(in, &sc->where_clauses[j], &here);
        }
        here.open_call = false;
        here = meet(&here, &falling);
        falling = dead_flow();
        uint32_t count = sc->stmt_count;
        bool falls = count > 0 && sc->stmts[count - 1]->kind == STMT_FALLTHROUGH;
        run_block(in, sc->stmts, falls ? count - 1 : count, &here);
        in->hidden.count = mark;
        if (falls) falling = here;
        else after = meet(&after, &here);
    }
    in->frames = fr.up;
    if (s->as.switch_stmt.case_count == 0) return;
    *f = meet(&after, &fr.left);
}

static void run_loop(Init *in, AstStmt *s, Flow *f, StrView label) {
    Frame fr;
    uint32_t mark = in->hidden.count;
    int constant = -1;
    if (s->kind == STMT_FOR_IN) eval(in, &s->as.for_in.sequence, f);
    push_frame(in, &fr, FRAME_LOOP, label);
    if (s->kind == STMT_REPEAT_WHILE) {
        run_block(in, s->as.repeat_while.body, s->as.repeat_while.body_count, f);
        *f = meet(f, &fr.next);
        eval(in, &s->as.repeat_while.cond, f);
        in->frames = fr.up;
        const AstExpr *cond = s->as.repeat_while.cond;
        if (cond && cond->kind == EXPR_BOOL && !f->dead) f->unsure = true;
        *f = meet(f, &fr.left);
        return;
    }
    Flow body;
    if (s->kind == STMT_WHILE) {
        constant = constant_condition(s->as.while_stmt.conds, s->as.while_stmt.cond_count);
        run_conditions(in, s->as.while_stmt.conds, s->as.while_stmt.cond_count, f);
        body = *f;
        run_block(in, s->as.while_stmt.body, s->as.while_stmt.body_count, &body);
    } else {
        body = *f;
        hide_pattern(in, s->as.for_in.pattern);
        eval(in, &s->as.for_in.where_expr, &body);
        run_block(in, s->as.for_in.body, s->as.for_in.body_count, &body);
    }
    in->hidden.count = mark;
    in->frames = fr.up;
    f->open_call = false;
    if (constant == 1) *f = fr.left; /* only `break` ends it */
    else *f = meet(f, &fr.left);
}

static void run_do(Init *in, AstStmt *s, Flow *f, StrView label) {
    Frame block, handler;
    bool has_catch = s->as.do_stmt.catch_count > 0, catches_all = false;
    push_frame(in, &block, FRAME_BLOCK, label);
    if (has_catch) push_frame(in, &handler, FRAME_CATCH, sv_empty());
    run_block(in, s->as.do_stmt.body, s->as.do_stmt.body_count, f);
    if (has_catch) in->frames = handler.up;
    Flow after = *f;
    for (uint32_t i = 0; i < s->as.do_stmt.catch_count && !in->failed; i++) {
        AstCatchClause *cc = &s->as.do_stmt.catches[i];
        uint32_t mark = in->hidden.count;
        Flow here = handler.thrown;
        catches_all |= cc->pattern_count == 0;
        for (uint32_t j = 0; j < cc->pattern_count; j++) {
            hide_pattern(in, cc->patterns[j]);
            eval(in, &cc->where_clauses[j], &here);
        }
        if (cc->pattern_count == 0) hide(in, ds_id(sv_from_cstr("error"), cc->loc));
        run_block(in, cc->body, cc->body_count, &here);
        in->hidden.count = mark;
        after = meet(&after, &here);
    }
    if (has_catch && !catches_all && !handler.thrown.dead) {
        handler.thrown.unsure = true; /* whether the patterns cover every error is not known here */
        may_throw(in, &handler.thrown);
    }
    in->frames = block.up;
    *f = meet(&after, &block.left);
}

static void run_jump(Init *in, const AstStmt *s, Flow *f) {
    StrView label = s->as.label.name;
    for (Frame *fr = in->frames; fr; fr = fr->up) {
        bool found = label.len > 0 ? sv_eq(fr->label, label)
                                   : fr->kind == FRAME_LOOP || (fr->kind == FRAME_SWITCH && s->kind == STMT_BREAK);
        if (!found) continue;
        Flow *to = s->kind == STMT_BREAK ? &fr->left : &fr->next;
        f->open_call = false;
        *to = meet(to, f);
        break;
    }
    *f = dead_flow();
}

static void run_decl(Init *in, AstDecl *d, Flow *f) {
    if (d->kind == DECL_FUNC) hide(in, d->as.func_decl.name);
    if (is_type_kind(d->kind) && d->kind != DECL_EXTENSION) hide(in, d->as.type_decl.name);
    if (d->kind == DECL_IF_CONFIG || d->kind == DECL_POUND_EXPR) {
        if (!f->set) fail_init(in, d->loc, "a #if or a macro, before it is initialized");
        return;
    }
    if (d->kind != DECL_VAR && d->kind != DECL_LET) return;
    for (uint32_t i = 0; i < d->as.var_decl.binding_count; i++) {
        AstPatternBinding *b = &d->as.var_decl.bindings[i];
        eval(in, &b->init, f);
        hide_pattern(in, b->pattern);
    }
}

static void run_expr_stmt(Init *in, AstStmt *s, Flow *f) {
    AstExpr *e = without_markers(s->as.expr);
    if (e->kind == EXPR_ASSIGN && sv_eq_cstr(e->as.op_expr.op, "=")) {
        run_assign(in, s, e, f);
        return;
    }
    if (is_statement_expr(e)) {
        run_stmt(in, e->as.stmt_expr.stmt, f, sv_empty());
        return;
    }
    eval(in, &s->as.expr, f);
    if (e->kind != EXPR_CALL || f->dead) return;
    int never = never_returns(in, e);
    if (never == 1) *f = dead_flow();
    else f->open_call = never < 0;
}

/* Statements that run later, or only in some builds: fine as long as they assign nothing that matters. */
static void run_later(Init *in, AstStmt *s, const Flow *f, const char *why) {
    if (f->set) return;
    Look l = { .in = in, .f = f };
    DsVisitor v = { .ctx = &l, .expr = look_at_expr, .decl = skip_functions };
    ds_walk_stmt(&v, &s, NULL);
    if (l.assigns || s->kind == STMT_IF_CONFIG) fail_init(in, s->loc, why);
}

static void run_stmt(Init *in, AstStmt *s, Flow *f, StrView label) {
    if (f->dead || in->failed) return;
    f->open_call = false;
    switch (s->kind) {
        case STMT_DECL: run_decl(in, s->as.decl, f); return;
        case STMT_EXPR: run_expr_stmt(in, s, f); return;
        case STMT_RETURN: eval(in, &s->as.expr, f); *f = dead_flow(); return;
        case STMT_THROW:
            eval(in, &s->as.expr, f);
            if (!f->dead) may_throw(in, f);
            *f = dead_flow();
            return;
        case STMT_BREAK: case STMT_CONTINUE: run_jump(in, s, f); return;
        case STMT_DEFER: run_later(in, s, f, "a defer that initializes something"); return;
        case STMT_IF_CONFIG: run_later(in, s, f, "a #if, before it is initialized"); return;
        case STMT_IF: run_if(in, s, f); return;
        case STMT_GUARD: run_guard(in, s, f); return;
        case STMT_SWITCH: run_switch(in, s, f, label); return;
        case STMT_FOR_IN: case STMT_WHILE: case STMT_REPEAT_WHILE: run_loop(in, s, f, label); return;
        case STMT_DO: run_do(in, s, f, label); return;
        case STMT_LABELED:
            if (s->as.labeled.stmt->kind == STMT_IF) {
                Frame fr;
                push_frame(in, &fr, FRAME_BLOCK, s->as.labeled.label.name);
                run_if(in, s->as.labeled.stmt, f);
                in->frames = fr.up;
                *f = meet(f, &fr.left);
                return;
            }
            run_stmt(in, s->as.labeled.stmt, f, s->as.labeled.label.name);
            return;
        case STMT_FALLTHROUGH: case STMT_ERROR: fail_init(in, s->loc, "a misplaced statement"); return;
    }
}

static void run_stmts(Init *in, AstStmt **stmts, uint32_t count, Flow *f) {
    for (uint32_t i = 0; i < count && !in->failed; i++) run_stmt(in, stmts[i], f, sv_empty());
}

/* ==== Types ==== */

typedef struct Prop {
    AstDecl *decl;
    AstPatternBinding *b;
    AstIdent name;
    Wrap *wrap;             /* NULL for a property without wrapper */
    AstExpr *moved;         /* its first value, once the initializers assign it */
    const AstAccessor *init_accessor;   /* computed, but this sets a stored property, which it stands for */
    bool set_through;       /* stored, and one with an init accessor stands for it */
    bool replaced;          /* ... and has a first value: that is used and not its own */
    bool open;              /* its type leaves arguments to the first value: `Set`, `State<_>!` */
} Prop;

struct TypeInfo {
    AstDecl *decl;
    StrView path;           /* `Outer.Inner`; empty for a local type */
    Prop *props;            /* every stored instance property, in order */
    uint32_t prop_count, wrapped_count;
    bool ifdef_storage, odd_storage;
    bool moves_values;
};

typedef struct PropList {
    DsVec items;
    bool odd;               /* a pattern that is not just a name */
} PropList;

static const AstAccessor *init_accessor(const AstPatternBinding *b) {
    for (uint32_t i = 0; i < b->accessor_count; i++) if (sv_eq_cstr(b->accessors[i].kind, "init")) return &b->accessors[i];
    return NULL;
}

static void add_props(Pass *p, const AstDecl *owner, AstDecl *d, Wrap *w, PropList *out) {
    const DsFacts *f = p->c->facts;
    if ((d->kind != DECL_VAR && d->kind != DECL_LET) || is_static(d)) return;
    for (uint32_t i = 0; i < d->as.var_decl.binding_count; i++) {
        AstPatternBinding *b = &d->as.var_decl.bindings[i];
        const AstAccessor *init = is_computed(b) ? init_accessor(b) : NULL;
        if (is_computed(b) && !init) continue;
        if (b->pattern->kind != PAT_IDENT) {
            out->odd = true;
            continue;
        }
        Prop *q = ARENA_ALLOC(p->c->arena, Prop);
        *q = (Prop){ .decl = d, .b = b, .name = b->pattern->as.ident, .wrap = w, .init_accessor = init,
                     .open = !w && f->leaves_out && f->leaves_out(f->ctx, owner, b) };
        ds_push(p->c, &out->items, q);
    }
}

static bool has_first_value(const Prop *q) {
    if (q->wrap) return q->wrap->start != START_NONE;
    if (q->b->init || q->moved || (q->decl->mods & MOD_LAZY)) return true;
    return q->decl->kind == DECL_VAR && is_optional_sugar(q->b->type);
}

static bool is_word_char(char ch) {
    return isalnum((unsigned char)ch) || ch == '_' || (unsigned char)ch >= 128u;
}

/* The next name in `@storageRestrictions(initializes: a, b, accesses: c)` that is initialized. */
static bool next_initialized(StrView args, uint32_t *at, bool *listed, StrView *name) {
    while (*at < args.len) {
        const uint32_t from = *at;
        while (*at < args.len && is_word_char(args.ptr[*at])) ++*at;
        if (*at == from) {
            ++*at;
            continue;
        }
        *name = sv_make(args.ptr + from, *at - from);
        uint32_t next = *at;
        while (next < args.len && args.ptr[next] == ' ') next++;
        if (next < args.len && args.ptr[next] == ':') *listed = sv_eq_cstr(*name, "initializes");
        else if (*listed) return true;
    }
    return false;
}

/* The storage nearly always stands right before or behind the property that sets it. */
static Prop *prop_near(const TypeInfo *info, uint32_t at, StrView name) {
    for (uint32_t by = 1; by <= at || at + by < info->prop_count; by++) {
        if (by <= at && sv_eq(info->props[at - by].name.name, name)) return &info->props[at - by];
        if (at + by < info->prop_count && sv_eq(info->props[at + by].name.name, name)) return &info->props[at + by];
    }
    return NULL;
}

static void link_init_accessors(TypeInfo *info) {
    for (uint32_t i = 0; i < info->prop_count; i++) {
        const Prop *q = &info->props[i];
        for (uint32_t j = 0; q->init_accessor && j < q->init_accessor->attrs.count; j++) {
            const AstAttr *a = &q->init_accessor->attrs.items[j];
            uint32_t at = 0;
            bool listed = false;
            StrView name;
            if (!sv_eq_cstr(a->name, "@storageRestrictions")) continue;
            while (next_initialized(a->raw_args, &at, &listed, &name)) {
                Prop *storage = prop_near(info, i, name);
                if (!storage) continue;
                storage->set_through = true;
                storage->replaced |= has_first_value(q);
            }
        }
    }
}

/* ---- Initializers that the source has ---- */

static DsWalk find_self_init(void *ctx, AstExpr **slot, const DsScope *scope) {
    (void)ctx;
    (void)scope;
    const AstExpr *e = *slot;
    if (e->kind == EXPR_CLOSURE) return DS_SKIP;
    bool is_init = e->kind == EXPR_MEMBER && e->as.member.base && e->as.member.base->kind == EXPR_SELF &&
                   sv_eq_cstr(e->as.member.member.name, "init");
    return is_init ? DS_STOP : DS_GO;
}

static bool is_delegating(AstDecl *init) {
    DsVisitor v = { .expr = find_self_init, .decl = skip_functions };
    for (uint32_t i = 0; i < init->as.func_decl.body_count; i++) {
        if (!ds_walk_stmt(&v, &init->as.func_decl.body[i], NULL)) return true;
    }
    return false;
}

static AstDecl *find_type_decl(AstDecl *const *decls, uint32_t count, StrView name) {
    for (uint32_t i = 0; i < count; i++) {
        AstDecl *d = decls[i];
        if (is_type_kind(d->kind) && d->kind != DECL_EXTENSION && sv_eq(d->as.type_decl.name.name, name)) return d;
    }
    return NULL;
}

/* ---- The memberwise initializer ---- */

typedef enum Access { ACCESS_PRIVATE, ACCESS_FILEPRIVATE, ACCESS_INTERNAL } Access;

static Access access_of(uint64_t mods) {
    if (mods & MOD_PRIVATE) return ACCESS_PRIVATE;
    return mods & MOD_FILEPRIVATE ? ACCESS_FILEPRIVATE : ACCESS_INTERNAL;
}

/* The most that anything in the type can have: a type that is private somewhere above is seen in its file only. */
static Access access_cap(const AstDecl *type, const DsScope *around) {
    if (access_of(type->mods) != ACCESS_INTERNAL) return ACCESS_FILEPRIVATE;
    for (const DsScope *s = around; s; s = s->parent) {
        if (!s->decl || !is_type_kind(s->decl->kind)) return ACCESS_FILEPRIVATE; /* a local type */
        if (access_of(s->decl->mods) != ACCESS_INTERNAL) return ACCESS_FILEPRIVATE;
    }
    return ACCESS_INTERNAL;
}

/* Could it be a parameter? A wrapped property that has a value and is private or fileprivate never is one. */
static bool is_memberwise(const Prop *q) {
    if (q->set_through) return false;
    if (q->wrap) return !has_first_value(q) || access_of(q->decl->mods) == ACCESS_INTERNAL;
    return q->decl->kind == DECL_VAR || !q->b->init;
}

typedef struct Memberwise {
    bool *in_main, *in_wide;    /* which properties are parameters; the wide one takes the private ones too */
    Access main_access, wide_access;
    bool any, differ;
    Access cap;                 /* properties with a value and less access than this are left out of the main one */
} Memberwise;

static Memberwise plan_memberwise(Pass *p, const TypeInfo *info, Access type_cap) {
    Memberwise m = { .main_access = ACCESS_INTERNAL, .wide_access = ACCESS_INTERNAL };
    m.in_main = ARENA_ALLOC_N(p->c->arena, bool, info->prop_count + 1);
    m.in_wide = ARENA_ALLOC_N(p->c->arena, bool, info->prop_count + 1);
    Access most = ACCESS_PRIVATE;
    for (uint32_t i = 0; i < info->prop_count; i++) {
        const Prop *q = &info->props[i];
        if (!is_memberwise(q)) continue;
        Access a = access_of(q->decl->mods);
        m.any = m.in_wide[i] = true;
        if (a > most) most = a;
        if (a < m.wide_access) m.wide_access = a;
    }
    m.cap = most < type_cap ? most : type_cap;
    for (uint32_t i = 0; i < info->prop_count; i++) {
        const Prop *q = &info->props[i];
        Access a = access_of(q->decl->mods);
        m.in_main[i] = m.in_wide[i] && !(has_first_value(q) && a < m.cap);
        m.differ |= m.in_main[i] != m.in_wide[i];
        if (m.in_main[i] && a < m.main_access) m.main_access = a;
    }
    return m;
}

/* The implicit initializer stays right if it can ignore the storage: that is private and has a value. */
static bool needs_memberwise(const TypeInfo *info, const Memberwise *m) {
    for (uint32_t i = 0; i < info->prop_count; i++) {
        if (info->props[i].wrap && m->in_wide[i]) return true;
    }
    return m->any && m->cap == ACCESS_PRIVATE;
}

/* ---- Values that can be computed twice without anyone noticing ---- */

static bool is_inert(const AstExpr *e);

static bool all_inert_args(const AstCallArg *args, uint32_t count) {
    for (uint32_t i = 0; i < count; i++) {
        if (!args[i].value || !is_inert(args[i].value)) return false;
    }
    return true;
}

static bool is_inert(const AstExpr *e) {
    switch (e->kind) {
        case EXPR_INT: case EXPR_FLOAT: case EXPR_STRING: case EXPR_BOOL: case EXPR_NIL: return true;
        case EXPR_CLOSURE: return e->as.closure.capture_count == 0;
        case EXPR_PREFIX: return without_sign(e) != e && is_literal(e);
        case EXPR_TUPLE: return all_inert_args(e->as.tuple.elems, e->as.tuple.elem_count);
        case EXPR_ARRAY:
            for (uint32_t i = 0; i < e->as.array.elem_count; i++) {
                if (!is_inert(e->as.array.elems[i])) return false;
            }
            return true;
        case EXPR_DICT:
            for (uint32_t i = 0; i < e->as.dict.elem_count; i++) {
                if (!is_inert(e->as.dict.elems[i].key) || !is_inert(e->as.dict.elems[i].value)) return false;
            }
            return true;
        case EXPR_CALL: return empty_collection_init(e);
        default: return false;
    }
}

static bool names_a_param(const AstDecl *init, const AstExpr *e) {
    for (uint32_t i = 0; e->kind == EXPR_IDENT && i < init->as.func_decl.param_count; i++) {
        if (sv_eq(init->as.func_decl.params[i].name.name, e->as.ident.name)) return true;
    }
    return false;
}

/* An initializer that only stores its parameters. */
static bool only_stores(const AstDecl *init) {
    for (uint32_t i = 0; i < init->as.func_decl.param_count; i++) {
        const AstExpr *d = init->as.func_decl.params[i].default_val;
        if (d && !is_inert(d)) return false;
    }
    for (uint32_t i = 0; i < init->as.func_decl.body_count; i++) {
        const AstStmt *s = init->as.func_decl.body[i];
        if (s->kind != STMT_EXPR || s->as.expr->kind != EXPR_ASSIGN) return false;
        const AstExpr *lhs = s->as.expr->as.op_expr.lhs, *rhs = s->as.expr->as.op_expr.rhs;
        bool to_self = lhs->kind == EXPR_MEMBER && lhs->as.member.base->kind == EXPR_SELF;
        if (!to_self && (lhs->kind != EXPR_IDENT || names_a_param(init, lhs))) return false;
        if (!is_inert(rhs) && !names_a_param(init, rhs)) return false;
    }
    return true;
}

static bool has_only_stored_vars(Pass *p, const AstDecl *type) {
    for (uint32_t i = 0; i < type->as.type_decl.member_count; i++) {
        const AstDecl *m = type->as.type_decl.members[i];
        if (m->kind == DECL_IF_CONFIG || m->kind == DECL_POUND_EXPR) return false;
        if ((m->kind != DECL_VAR && m->kind != DECL_LET) || is_static(m)) continue;
        for (uint32_t j = 0; j < m->attrs.count; j++) {
            const DsWrapper *w;
            if (classify(p, &m->attrs.items[j], &w) != ATTR_PLAIN) return false;
        }
        for (uint32_t j = 0; j < m->as.var_decl.binding_count; j++) {
            const AstPatternBinding *b = &m->as.var_decl.bindings[j];
            if (!is_computed(b) && b->init && !is_inert(b->init)) return false;
        }
    }
    return true;
}

/* A target that is computed would run its setter. */
static bool assigns_stored_only(const AstDecl *type, const AstDecl *init) {
    for (uint32_t i = 0; i < init->as.func_decl.body_count; i++) {
        const AstExpr *lhs = init->as.func_decl.body[i]->as.expr->as.op_expr.lhs;
        StrView name = lhs->kind == EXPR_MEMBER ? lhs->as.member.member.name : lhs->as.ident.name;
        bool stored = false;
        for (uint32_t j = 0; j < type->as.type_decl.member_count; j++) {
            const AstDecl *m = type->as.type_decl.members[j];
            if ((m->kind != DECL_VAR && m->kind != DECL_LET) || is_static(m)) continue;
            for (uint32_t k = 0; k < m->as.var_decl.binding_count; k++) {
                const AstPatternBinding *b = &m->as.var_decl.bindings[k];
                stored |= b->pattern->kind == PAT_IDENT && sv_eq(b->pattern->as.ident.name, name) && !is_computed(b);
            }
        }
        if (!stored) return false;
    }
    return true;
}

static StrView label_of(const AstParam *q) {
    return q->label.len > 0 ? q->label : q->name.name;
}

/* Could it be what makes the storage of this level? */
static bool may_start(const AstDecl *init, const Level *l, bool with_value) {
    uint32_t count = init->as.func_decl.param_count;
    const AstParam *params = init->as.func_decl.params;
    bool wraps = count > 0 && sv_eq_cstr(label_of(&params[0]), "wrappedValue");
    if (with_value) return wraps;
    for (uint32_t i = 0; i < count; i++) {
        bool given = false;
        for (uint32_t j = 0; j < l->arg_count; j++) {
            StrView label = l->args[j].label;
            given |= label.len > 0 ? sv_eq(label, label_of(&params[i])) : sv_eq_cstr(label_of(&params[i]), "_");
        }
        if (!given && !params[i].default_val) return false;
    }
    return true;
}

static bool wraps_quietly(Pass *p, const Level *l, bool with_value) {
    const AstDecl *d = l->w->decl;
    if (!d || (d->kind != DECL_STRUCT && d->kind != DECL_CLASS) || !has_only_stored_vars(p, d)) return false;
    if (d->as.type_decl.inherit_count > 0 && d->kind == DECL_CLASS) return false;
    for (uint32_t i = 0; i < d->as.type_decl.member_count; i++) {
        const AstDecl *m = d->as.type_decl.members[i];
        if (m->kind != DECL_INIT || !may_start(m, l, with_value)) continue;
        if (!only_stores(m) || !assigns_stored_only(d, m)) return false;
    }
    for (uint32_t i = 0; i < p->sf->decl_count; i++) { /* an extension may have a better match */
        const AstDecl *e = p->sf->decls[i];
        const AstType *t = e->kind == DECL_EXTENSION ? e->as.type_decl.ext_type : NULL;
        if (!t || t->kind != TYPE_NAMED || !sv_eq(t->as.named.name.name, d->as.type_decl.name.name)) continue;
        for (uint32_t j = 0; j < e->as.type_decl.member_count; j++) {
            const AstDecl *m = e->as.type_decl.members[j];
            if (m->kind == DECL_IF_CONFIG || (m->kind == DECL_INIT && may_start(m, l, with_value))) return false;
        }
    }
    return true;
}

static const AstDecl *type_of_file(const Pass *p, StrView name) {
    for (uint32_t i = 0; i < p->nominals.count; i++) {
        const AstDecl *d = (const AstDecl *)p->nominals.items[i];
        StrView own = d->kind == DECL_TYPEALIAS ? d->as.alias_decl.name.name : d->as.type_decl.name.name;
        if (sv_eq(own, name)) return d;
    }
    return NULL;
}

static DsWalk find_own_type(void *ctx, AstType **slot, const DsScope *scope) {
    (void)scope;
    const AstType *t = *slot;
    return t->kind == TYPE_NAMED && type_of_file((const Pass *)ctx, t->as.named.name.name) ? DS_STOP : DS_GO;
}

/* A literal of a type of the program calls an initializer that can do anything. */
static bool has_own_type(Pass *p, const AstType *t) {
    DsVisitor v = { .ctx = p, .type = find_own_type };
    return !walk_type_only(p->c, &v, t);
}

/* `.name` of an enum without anything to compute. */
static bool is_plain_case(const Pass *p, const AstExpr *e, const AstType *t) {
    if (e->kind != EXPR_IMPLICIT_MEMBER || !t || t->kind != TYPE_NAMED) return false;
    const AstDecl *d = type_of_file(p, t->as.named.name.name);
    if (!d || d->kind != DECL_ENUM) return false;
    for (uint32_t i = 0; i < d->as.type_decl.member_count; i++) {
        const AstDecl *m = d->as.type_decl.members[i];
        for (uint32_t j = 0; m->kind == DECL_ENUM_CASE && j < m->as.enum_case.elem_count; j++) {
            const AstEnumCaseElem *el = &m->as.enum_case.elems[j];
            if (sv_eq(el->name.name, e->as.ident.name) && el->assoc_count == 0) return true;
        }
    }
    return false;
}

static bool is_quiet_value(Pass *p, const AstExpr *e, const AstType *t) {
    if (e->kind == EXPR_NIL && is_optional_sugar(t)) return true;
    return is_plain_case(p, e, t) || (is_inert(e) && (e->kind == EXPR_CLOSURE || (t && !has_own_type(p, t))));
}

static bool has_quiet_start(Pass *p, const Prop *q) {
    /* Even a literal can run user code in an init accessor. A memberwise
     * argument must initialize its storage once, without calling the setter. */
    if (q->init_accessor && q->b->init) return false;
    if (!q->wrap) return !q->b->init || (q->decl->mods & MOD_LAZY) || is_quiet_value(p, q->b->init, q->b->type);
    const Wrap *w = q->wrap;
    if (w->value && !is_quiet_value(p, w->value, w->value_type)) return false;
    for (uint32_t i = 0; i < w->depth; i++) {
        if (!wraps_quietly(p, &w->levels[i], w->value != NULL) || !all_inert_args(w->levels[i].args, w->levels[i].arg_count)) return false;
    }
    return true;
}

/* ---- Values that can be destroyed without anyone noticing ---- */

static bool is_plain_data(const Pass *p, const AstType *t, const DsWrapper *w) {
    static const char *const k_plain[] = { "Int", "UInt", "Int8", "UInt8", "Int16", "UInt16", "Int32", "UInt32", "Int64",
                                           "UInt64", "Double", "Float", "Bool", "String", "Character", NULL };
    if (!t) return false;
    switch (sugar_kind(t)) {
        case TYPE_OPTIONAL: case TYPE_ARRAY: return is_plain_data(p, sugar_part(t, 0), w);
        case TYPE_IUO: return is_plain_data(p, t->as.unary.inner, w);
        case TYPE_DICT: return is_plain_data(p, sugar_part(t, 0), w) && is_plain_data(p, sugar_part(t, 1), w);
        case TYPE_TUPLE:
            for (uint32_t i = 0; i < t->as.tuple.elem_count; i++) {
                if (!is_plain_data(p, t->as.tuple.elems[i].type, w)) return false;
            }
            return true;
        case TYPE_NAMED: {
            if (t->as.named.base || t->as.named.generic_arg_count > 0) return false;
            Bound b = { .w = w, .count = w ? w->generic_param_count : 0 };
            uint32_t index;
            if (w && names_param(&b, t, &index)) return true; /* its value is asked about on its own */
            StrView name = t->as.named.name.name;
            return sv_among(name, k_plain) && !type_of_file(p, name);
        }
        default: return false;
    }
}

/* A wrapper that has nothing but plain data, and the value. */
static bool holds_plain_data(const Pass *p, const DsWrapper *w) {
    if (!w->decl || w->decl->kind != DECL_STRUCT) return false;
    for (uint32_t i = 0; i < w->decl->as.type_decl.member_count; i++) {
        const AstDecl *m = w->decl->as.type_decl.members[i];
        if (m->kind == DECL_IF_CONFIG || m->kind == DECL_POUND_EXPR) return false;
        if ((m->kind != DECL_VAR && m->kind != DECL_LET) || is_static(m)) continue;
        for (uint32_t j = 0; j < m->as.var_decl.binding_count; j++) {
            const AstPatternBinding *b = &m->as.var_decl.bindings[j];
            if (is_computed(b)) continue;
            bool literal = !b->type && b->init && is_literal(b->init) && is_inert(b->init);
            if (!literal && !is_plain_data(p, b->type, w)) return false;
        }
    }
    return true;
}

/* True if nobody can tell whether the old wrapper goes before or after the new one is made: either making one does
 * nothing but store, or nothing in the old one has a deinitializer. */
static bool replaces_unseen(Pass *p, const Wrap *w) {
    bool quiet = true, plain = is_plain_data(p, w->value_type, NULL);
    for (uint32_t i = 0; i < w->depth; i++) {
        const Level *l = &w->levels[i];
        quiet &= wraps_quietly(p, l, true) && all_inert_args(l->args, l->arg_count);
        plain &= holds_plain_data(p, l->w);
    }
    return quiet || plain;
}

/* ---- Making it ---- */

static AstType *prop_type(Pass *p, const Prop *q) {
    if (q->wrap) return q->wrap->value_type;
    if (q->open) return NULL;
    if (q->b->type) return q->b->type;
    const DsFacts *f = p->c->facts;
    return q->b->init && f->expr_type ? f->expr_type(f->ctx, q->b->init) : NULL;
}

/* Is it a function type, maybe through an alias in this file? */
static bool is_function_type(const Pass *p, const AstType *t) {
    for (uint32_t hops = 0; t && hops < 32; hops++) {
        while (t->kind == TYPE_ATTRIBUTED) t = t->as.attributed.inner;
        if (t->kind == TYPE_FUNC) return true;
        if (t->kind != TYPE_NAMED || t->as.named.base) return false;
        const AstType *next = NULL;
        for (uint32_t i = 0; i < p->sf->decl_count; i++) {
            const AstDecl *d = p->sf->decls[i];
            if (d->kind == DECL_TYPEALIAS && sv_eq(d->as.alias_decl.name.name, t->as.named.name.name)) {
                next = d->as.alias_decl.aliased_type;
            }
        }
        t = next;
    }
    return false;
}

static AstType *with_type_attrs(DsCtx *c, AstType *t, const char *const *names, uint32_t count) {
    AstType *out = t;
    if (t->kind != TYPE_ATTRIBUTED) {
        out = ds_unary_type(c, TYPE_ATTRIBUTED, NULL, t->loc);
        memset(&out->as, 0, sizeof(out->as));
        out->as.attributed.inner = t;
    }
    AstAttrList attrs = {0};
    for (uint32_t i = 0; i < count; i++) add_attr(c, &attrs, language_attr(names[i], t->loc));
    for (uint32_t i = 0; t->kind == TYPE_ATTRIBUTED && i < t->as.attributed.attrs.count; i++) {
        add_attr(c, &attrs, t->as.attributed.attrs.items[i]);
    }
    out->as.attributed.attrs = attrs;
    return out;
}

/* Does the parameter take a value of `x`, or a finished wrapper? */
static bool takes_value(const Wrap *w) {
    if (w->start == START_VALUE) return true;
    if (w->start != START_NONE) return false;
    for (uint32_t i = 0; i < w->depth; i++) {
        if (!w->levels[i].w->has_init_wrapped_only) return false;
    }
    return true;
}

static bool takes_autoclosure(const Wrap *w) {
    return takes_value(w) && w->levels[w->depth - 1].w->init_wrapped_autoclosure;
}

static AstType *memberwise_type(Pass *p, const Prop *q) {
    static const char *const k_auto[] = { "@autoclosure", "@escaping" };
    static const char *const k_escaping[] = { "@escaping" };
    DsCtx *c = p->c;
    if (q->wrap && !takes_value(q->wrap)) {
        if (q->wrap->infers) return type_of_property(c, q->wrap->storage, q->wrap->loc);
        return ds_clone_type(c, q->wrap->levels[0].type);
    }
    if (q->wrap && q->wrap->start == START_VALUE && q->wrap->value && q->wrap->value->kind == EXPR_NIL &&
        p->c->facts->nil_cmp_wrapped) {
        const Level *l = &q->wrap->levels[q->wrap->depth - 1];
        if (p->c->facts->nil_cmp_wrapped(p->c->facts->ctx, l->attr, l->args, l->arg_count)) {
            AstType *swift = ds_named_type(c, sv_from_cstr("Swift"), NULL, 0, q->decl->loc);
            swift->as.named.is_module = true;
            AstType *nc = ds_named_type(c, sv_from_cstr("_OptionalNilComparisonType"), NULL, 0, q->decl->loc);
            nc->as.named.base = swift;
            return nc;
        }
    }
    AstType *t = ds_clone_type(c, prop_type(p, q));
    const bool infers = !t;
    if (infers) t = type_of_property(c, q->name.name, q->decl->loc);
    if (q->wrap && takes_autoclosure(q->wrap)) {
        AstType *f = ds_named_type(c, sv_empty(), NULL, 0, t->loc);
        memset(&f->as, 0, sizeof(f->as));
        f->kind = TYPE_FUNC;
        f->as.func.ret_type = t;
        return with_type_attrs(c, f, k_auto, q->wrap->levels[q->wrap->depth - 1].w->init_wrapped_escapes ? 2 : 1);
    }
    if (!q->wrap && (q->decl->mods & MOD_LAZY)) return ds_unary_type(c, TYPE_OPTIONAL, t, t->loc);
    return infers || is_function_type(p, t) ? with_type_attrs(c, t, k_escaping, 1) : t;
}

static AstExpr *memberwise_default(DsCtx *c, const Prop *q) {
    if (!has_first_value(q)) return NULL;
    if (q->wrap) return takes_value(q->wrap) ? ds_clone_expr(c, q->wrap->value) : first_storage(c, q->wrap);
    if (q->decl->mods & MOD_LAZY) return ds_nil(c, q->decl->loc);
    const AstExpr *init = q->moved ? q->moved : q->b->init;
    return init ? ds_clone_expr(c, init) : ds_nil(c, q->decl->loc);
}

/* if let v = param { self.x = v } */
static AstStmt *store_lazy(DsCtx *c, const Prop *q, StrView param) {
    SrcLoc loc = q->decl->loc;
    StrView name = ds_fresh(c, "lazy");
    AstStmt *s = ds_stmt(c, STMT_IF, loc);
    AstCondition *cond = ARENA_ALLOC(c->arena, AstCondition);
    cond->kind = COND_BINDING;
    cond->loc = loc;
    cond->pattern = ds_name_pattern(c, name, loc);
    cond->expr = ds_ident(c, param, loc);
    s->as.if_stmt.conds = cond;
    s->as.if_stmt.cond_count = 1;
    s->as.if_stmt.then_body = one_stmt(c, ds_expr_stmt(c, assign_member(c, q->name, ds_ident(c, name, loc), loc)));
    s->as.if_stmt.then_count = 1;
    return s;
}

static AstStmt *store_param(DsCtx *c, const Prop *q, StrView param) {
    SrcLoc loc = q->decl->loc;
    AstExpr *value = ds_ident(c, param, loc);
    if (!q->wrap) {
        if (q->decl->mods & MOD_LAZY) return store_lazy(c, q, param);
        return ds_expr_stmt(c, assign_member(c, q->name, value, loc));
    }
    if (takes_autoclosure(q->wrap)) value = ds_call(c, value, NULL, NULL, 0, loc);
    if (takes_value(q->wrap)) value = wrapped_value(c, q->wrap, value, loc);
    return assign_initial(c, member_ident(c, ds_self(c, loc), ds_id(q->wrap->storage, loc), loc), value, loc);
}

static AstStmt *store_moved(DsCtx *c, const Prop *q) {
    SrcLoc loc = q->decl->loc;
    AstExpr *place = member_ident(c, ds_self(c, loc), q->wrap ? ds_id(q->wrap->storage, loc) : q->name, loc);
    return assign_initial(c, place, q->wrap ? first_storage(c, q->wrap) : ds_clone_expr(c, q->moved), loc);
}

static bool is_moved(const Prop *q) {
    return q->wrap ? q->wrap->drop_start : q->moved != NULL;
}

/* The initializer for the properties in `taken` (none if NULL); the moved values of the others are assigned. */
static AstDecl *make_init(Pass *p, const TypeInfo *info, const bool *taken, Access access) {
    DsCtx *c = p->c;
    AstDecl *d = ARENA_ALLOC(c->arena, AstDecl);
    d->kind = DECL_INIT;
    d->loc = info->decl->loc;
    d->mods = access == ACCESS_PRIVATE ? MOD_PRIVATE : access == ACCESS_FILEPRIVATE ? MOD_FILEPRIVATE : 0;
    d->as.func_decl.name = ds_id(sv_from_cstr("init"), d->loc);
    d->as.func_decl.params = ARENA_ALLOC_N(c->arena, AstParam, info->prop_count + 1);
    d->as.func_decl.has_body = true;
    d->as.func_decl.memberwise = taken != NULL;
    DsVec body = {0}, late = {0};
    for (uint32_t i = 0; i < info->prop_count; i++) {
        const Prop *q = &info->props[i];
        if (!taken || !taken[i]) {
            if (is_moved(q)) ds_push(c, &body, store_moved(c, q));
            continue;
        }
        AstParam *param = &d->as.func_decl.params[d->as.func_decl.param_count++];
        param->label = q->name.name;
        param->name = ds_id(ds_fresh(c, "member"), q->decl->loc);
        param->type = memberwise_type(p, q);
        param->default_val = memberwise_default(c, q);
        for (uint32_t j = 0; !q->wrap && j < q->decl->attrs.count; j++) { /* a builder also applies to the argument */
            const DsWrapper *w;
            if (classify(p, &q->decl->attrs.items[j], &w) == ATTR_BUILDER) add_attr(c, &param->attrs, q->decl->attrs.items[j]);
        }
        bool is_lazy = !q->wrap && (q->decl->mods & MOD_LAZY);
        ds_push(c, is_lazy ? &late : &body, store_param(c, q, param->name.name));
    }
    for (uint32_t i = 0; i < late.count; i++) ds_push(c, &body, late.items[i]); /* uses the setter, so `self` */
    d->as.func_decl.body = (AstStmt **)body.items;
    d->as.func_decl.body_count = body.count;
    return d;
}

/* `#line` and its like mean another place once they are in a default argument or in an initializer. */
static DsWalk find_place(void *ctx, AstExpr **slot, const DsScope *scope) {
    static const char *const k_places[] = { "#file", "#fileID", "#filePath", "#line", "#column", "#function",
                                            "#dsohandle", "#isolation", NULL };
    (void)ctx;
    (void)scope;
    return (*slot)->kind == EXPR_POUND_EXPR && sv_among((*slot)->as.pound.name, k_places) ? DS_STOP : DS_GO;
}

/* Visits everything that computes the first value. False if the visitor has stopped. */
static bool walk_start(const DsVisitor *v, const Prop *q) {
    if (!q->wrap) {
        AstExpr *init = q->moved ? q->moved : q->b->init;
        return ds_walk_expr(v, &init, NULL);
    }
    AstExpr *value = q->wrap->value;
    bool go = ds_walk_expr(v, &value, NULL);
    for (uint32_t i = 0; i < q->wrap->depth; i++) {
        const Level *l = &q->wrap->levels[i];
        for (uint32_t j = 0; j < l->arg_count; j++) {
            AstExpr *arg = l->args[j].value;
            go = go && ds_walk_expr(v, &arg, NULL);
        }
    }
    return go;
}

static bool start_says_where(const Prop *q) {
    DsVisitor v = { .expr = find_place };
    return !walk_start(&v, q);
}

static int derives_coding(const Pass *p, const TypeInfo *info);

/* An initializer of the source runs the first values of all properties before its body. The implicit one does not: it
 * uses only those that no argument replaces, and in the order of the properties. So where it matters, the values move
 * from the declarations into the initializers. */
static bool move_values(Pass *p, TypeInfo *info, const Memberwise *m) {
    bool in_body = false;
    const bool keeps_moved = derives_coding(p, info) != 0;
    for (uint32_t i = 0; i < info->prop_count; i++) {
        Prop *q = &info->props[i];
        bool taken = m->in_wide[i], quiet = has_quiet_start(p, q);
        bool moves = has_first_value(q) && !q->replaced && !quiet && (taken || in_body);
        /* From here on something is done in the body, so the values that follow must not come before it. */
        in_body |= moves || (taken && (q->wrap || q->init_accessor));
        if (!moves) continue;
        if (start_says_where(q)) return refuse(p, q->decl->loc, "#line or the like in the first value of a property");
        info->moves_values = true;
        if (q->wrap) {
            q->wrap->drop_start = true;
            q->wrap->keep_moved = keeps_moved;
            continue;
        }
        if (!q->b->type) q->b->type = prop_type(p, q);
        if (!q->b->type && !p->c->facts->infers_types) {
            return refuse_named(p, q->decl->loc, "the type of '", q->name.name, "' is not known");
        }
        q->moved = q->b->init;
        if (q->b->type && !q->init_accessor && !q->open && !keeps_moved) q->b->init = NULL;
        else q->b->init_is_moved = true;
    }
    return true;
}

static bool check_param_types(Pass *p, const TypeInfo *info, const Memberwise *m) {
    for (uint32_t i = 0; i < info->prop_count; i++) {
        const Prop *q = &info->props[i];
        if (!m->in_wide[i]) continue;
        if (!prop_type(p, q) && !p->c->facts->infers_types) {
            return refuse_named(p, q->decl->loc, "the type of '", q->name.name, "' is not known");
        }
        if (has_opaque(p->c, prop_type(p, q))) return refuse(p, q->decl->loc, "a stored property of an opaque type");
        if (q->wrap && takes_value(q->wrap) && q->wrap->levels[q->wrap->depth - 1].w->init_wrapped_mixed) {
            return refuse(p, q->decl->loc, "a memberwise initializer with a wrapper that takes some values as an autoclosure");
        }
        bool is_lazy = !q->wrap && (q->decl->mods & MOD_LAZY);
        if (is_lazy && q->b->accessor_count > 0) return refuse(p, q->decl->loc, "a lazy property with observers");
        int wrappers = q->wrap ? 0 : count_wrappers(p, &q->decl->attrs);
        if (wrappers != 0) return false;
    }
    return true;
}

static bool in_ifdef(AstDecl *const *members, uint32_t count, AstDeclKind kind) {
    for (uint32_t i = 0; i < count; i++) {
        const AstDecl *d = members[i];
        for (uint32_t j = 0; d->kind == DECL_IF_CONFIG && j < d->as.if_config.clause_count; j++) {
            const AstIfConfigClause *cl = &d->as.if_config.clauses[j];
            for (uint32_t k = 0; k < cl->decl_count; k++) {
                if (cl->decls[k]->kind == kind) return true;
            }
            if (in_ifdef(cl->decls, cl->decl_count, kind)) return true;
        }
    }
    return false;
}

static bool has_member_kind(const AstDecl *type, AstDeclKind kind) {
    for (uint32_t i = 0; i < type->as.type_decl.member_count; i++) {
        if (type->as.type_decl.members[i]->kind == kind) return true;
    }
    return false;
}

static bool names_codable(const AstType *t, const char *exact) {
    while (t->kind == TYPE_ATTRIBUTED) t = t->as.attributed.inner;
    if (t->kind == TYPE_COMPOSITION) {
        for (uint32_t i = 0; i < t->as.comp.type_count; i++) {
            if (names_codable(t->as.comp.types[i], exact)) return true;
        }
        return false;
    }
    return t->kind == TYPE_NAMED && (sv_eq_cstr(t->as.named.name.name, "Codable") ||
                                     sv_eq_cstr(t->as.named.name.name, exact));
}

/* The extensions of a type in this file: those whose type is written as its path. */
static StrView path_of_type(DsCtx *c, const AstType *t) {
    if (!t || t->kind != TYPE_NAMED) return sv_empty();
    if (!t->as.named.base) return t->as.named.name.name;
    StrView base = path_of_type(c, t->as.named.base);
    if (base.len == 0) return base;
    StrView tail = joined(c, ".", t->as.named.name.name);
    char *text = (char *)arena_alloc(c->arena, base.len + tail.len + 1, 1);
    memcpy(text, base.ptr, base.len);
    memcpy(text + base.len, tail.ptr, tail.len + 1);
    return sv_make(text, base.len + tail.len);
}

/* Is that the path of `t`? Compared from the end, as every type of a file is compared with every extension in it. */
static bool has_path(const AstType *t, StrView path) {
    for (; t && t->kind == TYPE_NAMED; t = t->as.named.base) {
        const StrView name = t->as.named.name.name;
        if (name.len > path.len || memcmp(path.ptr + path.len - name.len, name.ptr, name.len) != 0) return false;
        path.len -= name.len;
        if (!t->as.named.base) return path.len == 0;
        if (path.len == 0 || path.ptr[--path.len] != '.') return false;
    }
    return false;
}

static bool extends(const AstDecl *d, const TypeInfo *info) {
    return d->kind == DECL_EXTENSION && info->path.len > 0 && has_path(d->as.type_decl.ext_type, info->path);
}

static bool conforms_by_name(const Pass *p, const TypeInfo *info, const char *protocol) {
    for (uint32_t i = 0; i < info->decl->as.type_decl.inherit_count; i++) {
        if (names_codable(info->decl->as.type_decl.inherits[i], protocol)) return true;
    }
    for (uint32_t i = 0; i < p->sf->decl_count; i++) {
        const AstDecl *e = p->sf->decls[i];
        if (!extends(e, info)) continue;
        for (uint32_t j = 0; j < e->as.type_decl.inherit_count; j++) {
            if (names_codable(e->as.type_decl.inherits[j], protocol)) return true;
        }
    }
    return false;
}

static bool same_labels(const AstDecl *a, const AstDecl *b) {
    if (a->as.func_decl.param_count != b->as.func_decl.param_count) return false;
    for (uint32_t i = 0; i < a->as.func_decl.param_count; i++) {
        const AstParam *x = &a->as.func_decl.params[i], *y = &b->as.func_decl.params[i];
        StrView l = x->label.len ? x->label : x->name.name, r = y->label.len ? y->label : y->name.name;
        if (!sv_eq(l, r)) return false;
    }
    return true;
}

static bool extension_has_init(const Pass *p, const TypeInfo *info) {
    for (uint32_t i = 0; i < p->sf->decl_count; i++) {
        const AstDecl *e = p->sf->decls[i];
        if (!extends(e, info)) continue;
        if (has_member_kind(e, DECL_INIT) || in_ifdef(e->as.type_decl.members, e->as.type_decl.member_count, DECL_INIT)) {
            return true;
        }
    }
    return false;
}

static bool add_init(Pass *p, const TypeInfo *info, DsVec *members, AstDecl *init) {
    for (uint32_t i = 0; i < p->sf->decl_count; i++) {
        const AstDecl *e = p->sf->decls[i];
        if (!extends(e, info)) continue;
        for (uint32_t j = 0; j < e->as.type_decl.member_count; j++) {
            const AstDecl *m = e->as.type_decl.members[j];
            if (m->kind == DECL_INIT && same_labels(m, init)) {
                return refuse(p, m->loc, "an extension declares an initializer like the implicit one");
            }
        }
    }
    ds_push(p->c, members, init);
    return true;
}

static bool add_memberwise(Pass *p, TypeInfo *info, const DsScope *around, DsVec *members) {
    if (has_member_kind(info->decl, DECL_INIT)) return true;
    if (in_ifdef(info->decl->as.type_decl.members, info->decl->as.type_decl.member_count, DECL_INIT)) {
        return refuse(p, info->decl->loc, "an initializer in a #if decides whether there is an implicit one");
    }
    Memberwise m = plan_memberwise(p, info, access_cap(info->decl, around));
    if (info->ifdef_storage) return refuse(p, info->decl->loc, "a memberwise initializer with a property in a #if");
    if (!needs_memberwise(info, &m) && !extension_has_init(p, info)) {
        /* Every wrapped property is private and has a value. An init accessor would make it a private parameter. */
        for (uint32_t i = 0; i < info->prop_count; i++) {
            if (info->props[i].wrap) info->props[i].wrap->only_setter = true;
        }
        return true;
    }
    if (info->odd_storage) return refuse(p, info->decl->loc, "a memberwise initializer with a tuple of properties");
    if (!check_param_types(p, info, &m) || !move_values(p, info, &m)) return false;
    if (info->moves_values && conforms_by_name(p, info, "Decodable") && derives_coding(p, info) == 0) {
        return refuse(p, info->decl->loc, "init(from:) would no longer compute the first values of the properties");
    }
    bool all_start = true;
    for (uint32_t i = 0; i < info->prop_count; i++) all_start &= info->props[i].replaced || has_first_value(&info->props[i]);
    if (all_start && !add_init(p, info, members, make_init(p, info, NULL, ACCESS_INTERNAL))) return false;
    if (m.any && !add_init(p, info, members, make_init(p, info, m.in_main, m.main_access))) return false;
    return !m.differ || add_init(p, info, members, make_init(p, info, m.in_wide, m.wide_access));
}

/* ---- Coding keys ---- */

/* Outside of a type and its extensions the name alone means the keys of another type. */
static void note_key_use(Pass *p, bool is_member, const DsScope *scope) {
    p->keys_of_others |= is_member;
    for (; scope && !is_member; scope = scope->parent) {
        const DsVec *users = &p->key_users;
        const bool is_type = scope->decl && scope->decl->kind >= DECL_STRUCT && scope->decl->kind <= DECL_EXTENSION;
        if (!is_type || (users->count > 0 && users->items[users->count - 1] == scope->decl)) continue;
        ds_push(p->c, &p->key_users, scope->decl);
    }
}

static DsWalk note_keys_expr(void *ctx, AstExpr **slot, const DsScope *scope) {
    const AstExpr *e = *slot;
    const bool is_member = e->kind == EXPR_MEMBER;
    if (!is_member && e->kind != EXPR_IDENT) return DS_GO;
    if (sv_eq_cstr(is_member ? e->as.member.member.name : e->as.ident.name, "CodingKeys")) {
        note_key_use((Pass *)ctx, is_member, scope);
    }
    return DS_GO;
}

static DsWalk note_keys_type(void *ctx, AstType **slot, const DsScope *scope) {
    const AstType *t = *slot;
    if (t->kind == TYPE_NAMED && sv_eq_cstr(t->as.named.name.name, "CodingKeys")) {
        note_key_use((Pass *)ctx, t->as.named.base != NULL, scope);
    }
    return DS_GO;
}

/* One walk for all types of the file. */
static bool uses_coding_keys(Pass *p, const TypeInfo *info) {
    if (!p->key_users_noted) {
        DsVisitor v = { .ctx = p, .expr = note_keys_expr, .type = note_keys_type };
        ds_walk_file(&v, p->sf);
        p->key_users_noted = true;
    }
    if (p->keys_of_others) return true;
    for (uint32_t i = 0; i < p->key_users.count; i++) {
        const AstDecl *user = (const AstDecl *)p->key_users.items[i];
        if (user == info->decl || extends(user, info)) return true;
    }
    return false;
}

static AstExpr *string_literal(DsCtx *c, StrView text, SrcLoc loc) {
    char *lit = (char *)arena_alloc(c->arena, text.len + 3, 1);
    lit[0] = '"';
    memcpy(lit + 1, text.ptr, text.len);
    memcpy(lit + 1 + text.len, "\"", 2);
    AstExpr *e = ds_expr(c, EXPR_STRING, loc);
    e->as.lit = sv_make(lit, text.len + 2);
    return e;
}

static AstEnumCaseElem coding_case(DsCtx *c, const Prop *q) {
    AstEnumCaseElem el = { .name = q->name };
    if (!q->wrap) return el;
    el.name = ds_id(q->wrap->storage, q->decl->loc);
    el.raw_value = string_literal(c, q->name.name, q->decl->loc);
    return el;
}

/* `static var x: CodingKeys { ._x }`: lets code refer to the renamed case by the property's written name,
 * while `conf_synth_codable.c` skips non-case members and matches `case _x = "x"` to the backing storage. */
static AstDecl *make_key_alias(DsCtx *c, AstIdent orig, StrView storage, uint64_t mods) {
    AstExpr *target = ds_expr(c, EXPR_IMPLICIT_MEMBER, orig.loc);
    target->as.ident = ds_id(storage, orig.loc);
    AstType *type = ds_named_type(c, sv_from_cstr("CodingKeys"), NULL, 0, orig.loc);
    AstDecl *d = ds_var(c, true, orig.name, type, NULL, orig.loc);
    /* A `case` of a `private enum` is visible throughout the enclosing type and same-file extensions, not just the enum body. */
    uint64_t access = mods & (MOD_PUBLIC | MOD_PACKAGE | MOD_INTERNAL | MOD_FILEPRIVATE | MOD_PRIVATE);
    if (access == MOD_PRIVATE) access = 0;
    d->mods = access | (mods & MOD_NONISOLATED) | MOD_STATIC;
    AstPattern *pat = d->as.var_decl.bindings[0].pattern;
    if (pat && pat->kind == PAT_IDENT) pat->as.ident = orig;
    AstStmt **body = one_stmt(c, ds_return(c, target, orig.loc));
    AstPatternBinding *b = &d->as.var_decl.bindings[0];
    b->accessors = ARENA_ALLOC(c->arena, AstAccessor);
    b->accessors[0] = make_accessor("get", 0, body, 1);
    b->accessor_count = 1;
    b->has_accessor_block = true;
    return d;
}

static void append_members(DsCtx *c, AstDecl *owner, const DsVec *extra) {
    if (!extra->count) return;
    uint32_t old = owner->as.type_decl.member_count;
    AstDecl **members = ARENA_ALLOC_N(c->arena, AstDecl *, old + extra->count);
    for (uint32_t i = 0; i < old; i++) members[i] = owner->as.type_decl.members[i];
    for (uint32_t i = 0; i < extra->count; i++) members[old + i] = (AstDecl *)extra->items[i];
    owner->as.type_decl.members = members;
    owner->as.type_decl.member_count = old + extra->count;
}

/* private enum CodingKeys: String, CodingKey { case _x = "x", y } */
static AstDecl *make_coding_keys(DsCtx *c, const TypeInfo *info, bool add_aliases) {
    SrcLoc loc = info->decl->loc;
    AstDecl *cases = ARENA_ALLOC(c->arena, AstDecl), *d = ARENA_ALLOC(c->arena, AstDecl);
    DsVec aliases = {0};
    cases->kind = DECL_ENUM_CASE;
    cases->loc = loc;
    cases->as.enum_case.elems = ARENA_ALLOC_N(c->arena, AstEnumCaseElem, info->prop_count);
    for (uint32_t i = 0; i < info->prop_count; i++) {
        const Prop *q = &info->props[i];
        if ((q->decl->mods & MOD_LAZY) || q->init_accessor) continue; /* is not coded */
        cases->as.enum_case.elems[cases->as.enum_case.elem_count++] = coding_case(c, q);
        if (add_aliases && q->wrap) ds_push(c, &aliases, make_key_alias(c, q->name, q->wrap->storage, MOD_PRIVATE));
    }
    d->kind = DECL_ENUM;
    d->loc = loc;
    d->mods = MOD_PRIVATE;
    d->as.type_decl.name = ds_id(sv_from_cstr("CodingKeys"), loc);
    d->as.type_decl.inherits = ARENA_ALLOC_N(c->arena, AstType *, 2);
    d->as.type_decl.inherits[0] = ds_named_type(c, sv_from_cstr("String"), NULL, 0, loc);
    d->as.type_decl.inherits[1] = ds_named_type(c, sv_from_cstr("CodingKey"), NULL, 0, loc);
    d->as.type_decl.inherit_count = 2;
    d->as.type_decl.members = ARENA_ALLOC(c->arena, AstDecl *);
    d->as.type_decl.members[0] = cases;
    d->as.type_decl.member_count = 1;
    append_members(c, d, &aliases);
    return d;
}

static bool is_coding_init(const AstDecl *m, bool *encodes, bool *decodes) {
    if (m->kind != DECL_INIT && m->kind != DECL_FUNC) return false;
    if (m->as.func_decl.param_count != 1) return false;
    const AstParam *q = &m->as.func_decl.params[0];
    StrView label = q->label.len ? q->label : q->name.name;
    if (m->kind == DECL_INIT && sv_eq_cstr(label, "from")) *decodes = true;
    if (m->kind == DECL_FUNC && sv_eq_cstr(m->as.func_decl.name.name, "encode") && sv_eq_cstr(label, "to")) *encodes = true;
    return true;
}

/* 1: something is synthesized from the stored properties. 0: nothing. -1: not known. */
static int derives_coding(const Pass *p, const TypeInfo *info) {
    static const char *const k_others[] = { "Sendable", "Equatable", "Hashable", "Comparable", "Error", "Identifiable",
                                            "CustomStringConvertible", "CustomDebugStringConvertible", "AnyObject",
                                            NULL };
    bool encodes = false, decodes = false;
    for (uint32_t i = 0; i < info->decl->as.type_decl.member_count; i++) {
        is_coding_init(info->decl->as.type_decl.members[i], &encodes, &decodes);
    }
    for (uint32_t i = 0; i < p->sf->decl_count; i++) {
        const AstDecl *e = p->sf->decls[i];
        for (uint32_t j = 0; extends(e, info) && j < e->as.type_decl.member_count; j++) {
            is_coding_init(e->as.type_decl.members[j], &encodes, &decodes);
        }
    }
    if (encodes && decodes) return 0;
    if ((!encodes && conforms_by_name(p, info, "Encodable")) || (!decodes && conforms_by_name(p, info, "Decodable"))) {
        return 1;
    }
    const DsFacts *f = p->c->facts;
    bool known = false;
    bool codable = f->is_codable && f->is_codable(f->ctx, info->decl, &known);
    if (known) return codable;
    for (uint32_t i = 0; i < info->decl->as.type_decl.inherit_count; i++) {
        const AstType *t = info->decl->as.type_decl.inherits[i];
        while (t->kind == TYPE_ATTRIBUTED) t = t->as.attributed.inner;
        if (t->kind == TYPE_SUPPRESSED) continue;
        if (t->kind == TYPE_NAMED && !t->as.named.base && sv_among(t->as.named.name.name, k_others)) continue;
        return -1;
    }
    return 0;
}

static bool rename_coding_case(Pass *p, const TypeInfo *info, AstEnumCaseElem *el, uint64_t alias_mods, DsVec *aliases) {
    for (uint32_t i = 0; i < info->prop_count; i++) {
        const Prop *q = &info->props[i];
        if (!q->wrap || !sv_eq(q->name.name, el->name.name)) continue;
        AstIdent orig = el->name;
        if (!el->raw_value) el->raw_value = string_literal(p->c, orig.name, orig.loc);
        el->name = ds_id(q->wrap->storage, orig.loc);
        if (aliases) ds_push(p->c, aliases, make_key_alias(p->c, orig, q->wrap->storage, alias_mods));
    }
    return true;
}

static bool rename_coding_keys(Pass *p, const TypeInfo *info, AstDecl *keys) {
    if (keys->kind != DECL_ENUM) return refuse(p, keys->loc, "CodingKeys that are no enum");
    const bool add_aliases = uses_coding_keys(p, info);
    bool is_string = false;
    for (uint32_t i = 0; i < keys->as.type_decl.inherit_count; i++) {
        const AstType *t = keys->as.type_decl.inherits[i];
        StrView name = t->kind == TYPE_NAMED ? t->as.named.name.name : sv_empty();
        if (sv_eq_cstr(name, "String")) is_string = true;
        else if (!sv_eq_cstr(name, "CodingKey")) return refuse(p, keys->loc, "CodingKeys with another raw type");
    }
    for (uint32_t i = 0; i < keys->as.type_decl.member_count; i++) {
        if (keys->as.type_decl.members[i]->kind != DECL_ENUM_CASE) return refuse(p, keys->loc, "CodingKeys with members");
    }
    if (!is_string) {
        uint32_t count = keys->as.type_decl.inherit_count;
        AstType **inherits = ARENA_ALLOC_N(p->c->arena, AstType *, count + 1);
        inherits[0] = ds_named_type(p->c, sv_from_cstr("String"), NULL, 0, keys->loc);
        for (uint32_t i = 0; i < count; i++) inherits[i + 1] = keys->as.type_decl.inherits[i];
        keys->as.type_decl.inherits = inherits;
        keys->as.type_decl.inherit_count = count + 1;
    }
    DsVec aliases = {0};
    uint64_t alias_mods = keys->mods | (actor_among(p, &keys->attrs) ? MOD_NONISOLATED : 0);
    for (uint32_t i = 0; i < keys->as.type_decl.member_count; i++) {
        AstDecl *m = keys->as.type_decl.members[i];
        for (uint32_t j = 0; j < m->as.enum_case.elem_count; j++) {
            rename_coding_case(p, info, &m->as.enum_case.elems[j], alias_mods, add_aliases ? &aliases : NULL);
        }
    }
    append_members(p->c, keys, &aliases);
    return true;
}

/* Synthesized Codable names each key after the stored property. The key of `_x` must stay "x". */
static bool keep_coding_keys(Pass *p, const TypeInfo *info, DsVec *members) {
    int derives = derives_coding(p, info);
    if (derives == 0) return true;
    AstDecl *const *own = info->decl->as.type_decl.members;
    uint32_t count = info->decl->as.type_decl.member_count;
    for (uint32_t i = 0; i < count; i++) {
        bool alias = own[i]->kind == DECL_TYPEALIAS && sv_eq_cstr(own[i]->as.alias_decl.name.name, "CodingKeys");
        if (alias) return refuse(p, own[i]->loc, "CodingKeys that are an alias");
    }
    AstDecl *keys = find_type_decl(own, count, sv_from_cstr("CodingKeys"));
    for (uint32_t i = 0; !keys && i < p->sf->decl_count; i++) {
        const AstDecl *e = p->sf->decls[i];
        if (extends(e, info)) {
            keys = find_type_decl(e->as.type_decl.members, e->as.type_decl.member_count, sv_from_cstr("CodingKeys"));
        }
    }
    if (keys) return rename_coding_keys(p, info, keys);
    if (info->ifdef_storage || info->odd_storage) {
        return refuse(p, info->decl->loc, "coding keys for a property in a #if or a tuple");
    }
    ds_push(p->c, members, make_coding_keys(p->c, info, uses_coding_keys(p, info)));
    return true;
}

/* ---- One type ---- */

static bool has_wrapped_params(Pass *p, const AstParam *params, uint32_t count) {
    for (uint32_t i = 0; i < count; i++) {
        if (params[i].attrs.count > 0 && count_wrappers(p, &params[i].attrs) > 0) return true;
    }
    return false;
}

/* Reads every wrapped property in a list of members. False after a refusal. */
static bool read_members(Pass *p, const AstDecl *type, AstDecl **members, uint32_t count, bool in_if, TypeInfo *info,
                         PropList *props, DsVec *wraps) {
    bool ok = true;
    for (uint32_t i = 0; i < count; i++) {
        AstDecl *d = members[i];
        Wrap *w = NULL;
        if (d->kind == DECL_IF_CONFIG) {
            for (uint32_t j = 0; j < d->as.if_config.clause_count; j++) {
                const AstIfConfigClause *cl = &d->as.if_config.clauses[j];
                ok &= read_members(p, type, cl->decls, cl->decl_count, true, info, props, wraps);
            }
        }
        if (d->kind != DECL_VAR && d->kind != DECL_LET) {
            ds_push(p->c, wraps, NULL);
            continue;
        }
        int wrappers = d->attrs.count > 0 ? count_wrappers(p, &d->attrs) : 0;
        if (wrappers < 0) ok = false;
        if (wrappers > 0) {
            Where where = is_static(d)                ? IN_STATIC
                          : type->kind == DECL_STRUCT ? IN_STRUCT
                          : type->kind == DECL_CLASS  ? IN_CLASS
                                                      : IN_ACTOR;
            bool can_store = is_static(d) || (type->kind != DECL_ENUM && type->kind != DECL_EXTENSION);
            if (type->kind == DECL_PROTOCOL || !can_store) ok = refuse(p, d->loc, "a property wrapper on a member that cannot be stored");
            else w = read_wrapped(p, d, (uint32_t)wrappers, where, type);
            ok &= w != NULL;
            if (w && !is_static(d)) info->wrapped_count++;
        }
        ds_push(p->c, wraps, w);
        uint32_t before = props->items.count;
        add_props(p, type, d, w, props);
        info->ifdef_storage |= in_if && (props->items.count > before || props->odd);
    }
    return ok;
}

/* Puts the results in the place of the wrapped properties. `next` counts through what read_members has found. */
static bool splice_members(Pass *p, AstDecl ***members, uint32_t *count, const DsVec *wraps, uint32_t *next, DsVec *extra) {
    DsVec out = {0};
    bool changed = false;
    for (uint32_t i = 0; i < *count; i++) {
        AstDecl *d = (*members)[i];
        if (d->kind == DECL_IF_CONFIG) {
            for (uint32_t j = 0; j < d->as.if_config.clause_count; j++) {
                AstIfConfigClause *cl = &d->as.if_config.clauses[j];
                if (!splice_members(p, &cl->decls, &cl->decl_count, wraps, next, NULL)) return false;
            }
        }
        Wrap *w = (Wrap *)wraps->items[(*next)++];
        if (!w) {
            ds_push(p->c, &out, d);
            continue;
        }
        changed = true;
        if (!rewrite_wrapped(p, w, &out)) return false;
    }
    for (uint32_t i = 0; extra && i < extra->count; i++) ds_push(p->c, &out, extra->items[i]);
    if (!changed && !(extra && extra->count)) return true;
    *members = (AstDecl **)out.items;
    *count = out.count;
    return true;
}

static StrView type_path(Pass *p, const AstDecl *type, const DsScope *around) {
    StrView path = type->as.type_decl.name.name;
    for (const DsScope *s = around; s; s = s->parent) {
        if (!s->decl || !is_type_kind(s->decl->kind)) return sv_empty();
        StrView outer = s->decl->kind == DECL_EXTENSION ? path_of_type(p->c, s->decl->as.type_decl.ext_type)
                                                        : s->decl->as.type_decl.name.name;
        StrView tail = joined(p->c, ".", path);
        char *text = (char *)arena_alloc(p->c->arena, outer.len + tail.len + 1, 1);
        memcpy(text, outer.ptr, outer.len);
        memcpy(text + outer.len, tail.ptr, tail.len + 1);
        path = sv_make(text, outer.len + tail.len);
        if (s->decl->kind == DECL_EXTENSION) break;
    }
    return path;
}

/* In mode 5 a type takes over the global actor that its wrappers have. */
static bool take_over_actor(Pass *p, const TypeInfo *info) {
    AstDecl *d = info->decl;
    if (p->c->swift_major >= 6 || (d->kind != DECL_STRUCT && d->kind != DECL_CLASS)) return true;
    if ((d->mods & MOD_NONISOLATED) || actor_among(p, &d->attrs)) return true;
    DsWrapperActor actor = {0};
    for (uint32_t i = 0; i < info->prop_count; i++) {
        const Wrap *w = info->props[i].wrap;
        if (!w || !w->value_actor.attr || w->where == IN_STATIC) continue;
        bool all = w->type_actor.attr || !w->levels[0].w->has_projected ||
                   same_actor(w->projected_actor.attr, w->value_actor.attr);
        if (!all) continue;
        if (!actor.attr) actor = w->value_actor;
        else if (!same_actor(actor.attr, w->value_actor.attr)) return true;
        else actor.older &= w->value_actor.older;
    }
    if (actor.attr) add_actor(p->c, &d->attrs, actor);
    return true;
}

static void rewrite_type(Pass *p, AstDecl *type, const DsScope *around) {
    TypeInfo *info = ARENA_ALLOC(p->c->arena, TypeInfo);
    PropList props = {0};
    DsVec wraps = {0}, extra = {0};
    info->decl = type;
    AstDecl ***members = &type->as.type_decl.members;
    uint32_t *count = &type->as.type_decl.member_count;
    if (!read_members(p, type, *members, *count, false, info, &props, &wraps)) return;
    bool any = false;
    for (uint32_t i = 0; i < wraps.count; i++) any |= wraps.items[i] != NULL;
    if (!any) return;
    info->prop_count = props.items.count;
    info->props = ARENA_ALLOC_N(p->c->arena, Prop, info->prop_count + 1);
    for (uint32_t i = 0; i < info->prop_count; i++) info->props[i] = *(const Prop *)props.items.items[i];
    info->odd_storage = props.odd;
    link_init_accessors(info);
    if (info->wrapped_count > 0) {
        info->path = type_path(p, type, around);
        if (!take_over_actor(p, info) || !keep_coding_keys(p, info, &extra)) return;
        if (type->kind == DECL_STRUCT) {
            if (!add_memberwise(p, info, around, &extra)) return;
            if (info->path.len > 0) ds_push(p->c, &p->types, info);
        }
    }
    uint32_t next = 0;
    splice_members(p, members, count, &wraps, &next, &extra);
}

static DsWalk find_param_use(void *ctx, AstExpr **slot, const DsScope *scope) {
    (void)scope;
    return names_a_param((const AstDecl *)ctx, *slot) ? DS_STOP : DS_GO;
}

/* In front of the body of `init` a parameter would hide what a first value means. */
static bool hides_names(AstDecl *init, const TypeInfo *info) {
    DsVisitor v = { .ctx = init, .expr = find_param_use };
    for (uint32_t i = 0; i < info->prop_count; i++) {
        if (is_moved(&info->props[i]) && !walk_start(&v, &info->props[i])) return true;
    }
    return false;
}

/* Initializers in extensions of a struct, which may assign the stored properties themselves. */
static void rewrite_extension_inits(Pass *p) {
    for (uint32_t i = 0; i < p->types.count; i++) {
        const TypeInfo *info = (const TypeInfo *)p->types.items[i];
        for (uint32_t j = 0; j < p->sf->decl_count; j++) {
            AstDecl *e = p->sf->decls[j];
            if (!extends(e, info)) continue;
            for (uint32_t k = 0; info->moves_values && k < e->as.type_decl.member_count; k++) {
                AstDecl *m = e->as.type_decl.members[k];
                if (m->kind != DECL_INIT || is_delegating(m)) continue;
                if (hides_names(m, info)) {
                    refuse(p, m->loc, "a parameter has the name of something in the first value of a property");
                    continue;
                }
                DsVec body = {0};
                for (uint32_t q = 0; q < info->prop_count; q++) {
                    if (is_moved(&info->props[q])) ds_push(p->c, &body, store_moved(p->c, &info->props[q]));
                }
                for (uint32_t q = 0; q < m->as.func_decl.body_count; q++) ds_push(p->c, &body, m->as.func_decl.body[q]);
                m->as.func_decl.body = (AstStmt **)body.items;
                m->as.func_decl.body_count = body.count;
            }
        }
    }
}

/* ==== Local variables ==== */

/* Follows a variable without a first value through the rest of its block. */
static bool rewrite_local_starts(Pass *p, const Wrap *w, AstStmt **rest, uint32_t count) {
    Init in = { .p = p, .wrap = w };
    Flow f = {0};
    run_stmts(&in, rest, count, &f);
    return !in.failed;
}

static void rewrite_stmts(Pass *p, AstStmt ***stmts, uint32_t *count) {
    DsVec out = {0};
    bool changed = false;
    for (uint32_t i = 0; i < *count; i++) {
        AstStmt *s = (*stmts)[i];
        AstDecl *d = s->kind == STMT_DECL ? s->as.decl : NULL;
        bool is_var = d && (d->kind == DECL_VAR || d->kind == DECL_LET);
        int wrappers = is_var && d->attrs.count > 0 ? count_wrappers(p, &d->attrs) : 0;
        Wrap *w = wrappers > 0 ? read_wrapped(p, d, (uint32_t)wrappers, IN_LOCAL, NULL) : NULL;
        DsVec decls = {0};
        bool ok = w && (w->start != START_NONE || rewrite_local_starts(p, w, *stmts + i + 1, *count - i - 1));
        if (!ok || !rewrite_wrapped(p, w, &decls)) {
            ds_push(p->c, &out, s);
            continue;
        }
        changed = true;
        for (uint32_t j = 0; j < decls.count; j++) ds_push(p->c, &out, ds_decl_stmt(p->c, (AstDecl *)decls.items[j]));
    }
    if (!changed) return;
    *stmts = (AstStmt **)out.items;
    *count = out.count;
}

static void rewrite_clauses(Pass *p, AstIfConfigClause *clauses, uint32_t count) {
    for (uint32_t i = 0; i < count; i++) {
        rewrite_stmts(p, &clauses[i].stmts, &clauses[i].stmt_count);
        for (uint32_t j = 0; j < clauses[i].case_count; j++) {
            rewrite_stmts(p, &clauses[i].cases[j].stmts, &clauses[i].cases[j].stmt_count);
        }
    }
}

/* ==== Parameters ==== */

typedef struct LabelSearch {
    StrView name;
} LabelSearch;

static DsWalk find_label(void *ctx, AstExpr **slot, const DsScope *scope) {
    (void)scope;
    StrView name = ((const LabelSearch *)ctx)->name;
    const AstExpr *e = *slot;
    for (uint32_t i = 0; e->kind == EXPR_CALL && i < e->as.call.arg_count; i++) {
        if (sv_eq(e->as.call.args[i].label, name)) return DS_STOP;
    }
    return DS_GO;
}

static bool is_void_type(const AstType *t) {
    if (!t) return true;
    if (t->kind == TYPE_TUPLE) return t->as.tuple.elem_count == 0;
    return t->kind == TYPE_NAMED && !t->as.named.base && sv_eq_cstr(t->as.named.name.name, "Void");
}

/* A body that is one expression returns it. With more statements before it, that must be said. */
static bool say_return(Pass *p, AstStmt **body, uint32_t count, SrcLoc loc) {
    if (count != 1) return true;
    AstStmt *s = body[0];
    if (s->kind == STMT_EXPR) {
        body[0] = ds_return(p->c, s->as.expr, s->loc);
        return true;
    }
    if (s->kind == STMT_IF_CONFIG) return refuse(p, loc, "a body that is a #if, with a wrapped parameter");
    AstExprKind k = s->kind == STMT_IF ? EXPR_IF : s->kind == STMT_SWITCH ? EXPR_SWITCH : s->kind == STMT_DO ? EXPR_DO : EXPR_ERROR;
    if (k == EXPR_ERROR || stmts_return(body, 1)) return true;
    AstExpr *e = ds_expr(p->c, k, s->loc);
    e->as.stmt_expr.stmt = s;
    body[0] = ds_return(p->c, e, s->loc);
    return true;
}

/* The storage and the accessors of one parameter, in front of the body. */
static bool add_param_decls(Pass *p, Wrap *w, AstExpr *storage, DsVec *out) {
    bool ok;
    AstDecl *projection = make_projection(p, w, &ok);
    if (!ok) return false;
    AstDecl *s = make_storage(p->c, w);
    s->as.var_decl.bindings[0].init = storage;
    Accessors a = value_accessors(p->c, w, NULL);
    AstDecl *x = ds_var(p->c, true, w->name.name, ds_clone_type(p->c, w->value_type), NULL, w->loc);
    x->as.var_decl.bindings[0].pattern->as.ident.backticked = w->name.backticked;
    set_accessors(p->c, &x->as.var_decl.bindings[0], &a);
    ds_push(p->c, out, ds_decl_stmt(p->c, s));
    ds_push(p->c, out, ds_decl_stmt(p->c, x));
    if (projection) ds_push(p->c, out, ds_decl_stmt(p->c, projection));
    p->c->rewrites++;
    return true;
}

static bool pattern_binds(const AstPattern *pat, StrView name) {
    if (!pat) return false;
    switch (pat->kind) {
        case PAT_IDENT: return sv_eq(pat->as.ident.name, name);
        case PAT_VALUE_BINDING: return pattern_binds(pat->as.binding.inner, name);
        case PAT_TUPLE:
            for (uint32_t i = 0; i < pat->as.tuple.elem_count; i++) {
                if (pattern_binds(pat->as.tuple.elems[i].pat, name)) return true;
            }
            return false;
        case PAT_ENUM_CASE: return pattern_binds(pat->as.enum_case.sub_pat, name);
        case PAT_OPTIONAL: return pattern_binds(pat->as.optional.inner, name);
        case PAT_IS: return pattern_binds(pat->as.is_pat.sub, name);
        default: return false;
    }
}

static bool stmt_binds(const AstStmt *s, StrView name) {
    if (s->kind == STMT_GUARD) {
        for (uint32_t i = 0; i < s->as.if_stmt.cond_count; i++) {
            if (pattern_binds(s->as.if_stmt.conds[i].pattern, name)) return true;
        }
    }
    const AstDecl *d = s->kind == STMT_DECL ? s->as.decl : NULL;
    if (!d) return false;
    if (d->kind == DECL_FUNC) return sv_eq(d->as.func_decl.name.name, name);
    for (uint32_t i = 0; (d->kind == DECL_VAR || d->kind == DECL_LET) && i < d->as.var_decl.binding_count; i++) {
        if (pattern_binds(d->as.var_decl.bindings[i].pattern, name)) return true;
    }
    return false;
}

/* A body may declare the name of a parameter again, but not that of a variable next to it: that takes a block. */
static void keep_shadows(Pass *p, const DsVec *wraps, AstStmt ***body, uint32_t *count, SrcLoc loc) {
    bool shadows = false;
    for (uint32_t i = 0; i < wraps->count; i++) {
        const Wrap *w = (const Wrap *)wraps->items[i];
        for (uint32_t j = 0; w && j < *count; j++) {
            const AstStmt *s = (*body)[j];
            shadows |= stmt_binds(s, w->name.name) || stmt_binds(s, w->storage) || stmt_binds(s, w->projection);
        }
    }
    if (!shadows) return;
    AstStmt *block = ds_stmt(p->c, STMT_DO, loc);
    block->as.do_stmt.body = *body;
    block->as.do_stmt.body_count = *count;
    *body = one_stmt(p->c, block);
    *count = 1;
}

static void prepend_stmts(Pass *p, DsVec *before, AstStmt ***body, uint32_t *count) {
    for (uint32_t i = 0; i < *count; i++) ds_push(p->c, before, (*body)[i]);
    *body = (AstStmt **)before->items;
    *count = before->count;
}

/* In a function type a wrapper with init(projectedValue:) is visible: callers make it, or pass `$x:`. That is the same
 * as making it in the function only if nothing is evaluated in between and nobody else can call the function. */
static bool check_visible_wrapper(Pass *p, const AstDecl *f, uint32_t index, const Wrap *w, const DsScope *around) {
    const Level *l = &w->levels[0];
    if (l->w->init_projected_mixed && l->w->has_projected && !l->attr->has_args) {
        return refuse(p, w->loc, "a parameter whose wrapper has an init(projectedValue:) for some types only");
    }
    if (!l->w->has_init_projected || !l->w->has_projected || l->attr->has_args) return true;
    bool local = around && (around->closure || around->accessor || !around->decl || !is_type_kind(around->decl->kind));
    if (!local && !(f->mods & (MOD_PRIVATE | MOD_FILEPRIVATE))) {
        return refuse(p, w->loc, "a parameter whose wrapper is made by the callers of the function");
    }
    LabelSearch s = { w->projection };
    DsVisitor v = { .ctx = &s, .expr = find_label };
    bool last = index + 1 == f->as.func_decl.param_count;
    if (last && ds_walk_file(&v, p->sf)) return true;
    return refuse(p, w->loc, "a wrapped parameter that callers may pass as a projection or evaluate in another order");
}

static Wrap *read_param(Pass *p, AstParam *q, uint32_t wrapper_count) {
    Wrap *w = ARENA_ALLOC(p->c->arena, Wrap);
    w->loc = q->name.loc;
    w->where = IN_PARAM;
    set_names(p->c, w, q->name);
    if (!find_levels(p, w, &q->attrs, wrapper_count)) return NULL;
    AstType *t = q->type;
    if (t->kind == TYPE_ATTRIBUTED && t->as.attributed.specifier.len > 0) {
        refuse(p, w->loc, "a wrapped parameter with an ownership specifier");
        return NULL;
    }
    if (q->is_variadic || has_opaque(p->c, t)) {
        refuse(p, w->loc, "a wrapped parameter that is variadic or of an opaque type");
        return NULL;
    }
    if (t->kind == TYPE_ATTRIBUTED) {
        t = t->as.attributed.inner; /* `@escaping` is a property of the parameter */
        if (q->type->as.attributed.attrs.count != 1 ||
            !sv_eq_cstr(q->type->as.attributed.attrs.items[0].name, "@escaping")) {
            refuse(p, w->loc, "a wrapped parameter with attributes on its type");
            return NULL;
        }
    }
    for (uint32_t i = 0; i < w->depth; i++) {
        if (w->levels[i].attr->has_args ? w->levels[i].w->has_init_wrapped : w->levels[i].w->has_init_wrapped_only)
            continue;
        refuse(p, w->loc, "a wrapped parameter whose wrapper has no init(wrappedValue:)");
        return NULL;
    }
    return find_types(p, w, t) && find_actors(p, w) ? w : NULL;
}

static void rewrite_params(Pass *p, AstDecl *f, const DsScope *around) {
    if (!has_wrapped_params(p, f->as.func_decl.params, f->as.func_decl.param_count)) return;
    if (f->kind == DECL_SUBSCRIPT || !f->as.func_decl.has_body) {
        refuse(p, f->loc, "a wrapped parameter of a subscript or of a function without body");
        return;
    }
    for (uint32_t i = 0; i < f->attrs.count; i++) {
        const DsWrapper *w;
        if (classify(p, &f->attrs.items[i], &w) == ATTR_PLAIN) continue;
        refuse(p, f->loc, "a wrapped parameter of a function with a result builder or an unknown attribute");
        return;
    }
    DsVec before = {0}, wraps = {0};
    for (uint32_t i = 0; i < f->as.func_decl.param_count; i++) {
        AstParam *q = &f->as.func_decl.params[i];
        int wrappers = q->attrs.count > 0 ? count_wrappers(p, &q->attrs) : 0;
        if (wrappers < 0) return;
        Wrap *w = wrappers > 0 ? read_param(p, q, (uint32_t)wrappers) : NULL;
        if (wrappers > 0 && (!w || !check_visible_wrapper(p, f, i, w, around))) return;
        ds_push(p->c, &wraps, w);
    }
    bool returns = f->kind == DECL_FUNC && !is_void_type(f->as.func_decl.ret_type);
    if (returns && !say_return(p, f->as.func_decl.body, f->as.func_decl.body_count, f->loc)) return;
    for (uint32_t i = 0; i < f->as.func_decl.param_count; i++) {
        Wrap *w = (Wrap *)wraps.items[i];
        if (!w) continue;
        AstParam *q = &f->as.func_decl.params[i];
        StrView name = ds_fresh(p->c, "param");
        if (!add_param_decls(p, w, wrapped_value(p->c, w, ds_ident(p->c, name, w->loc), w->loc), &before)) return;
        if (q->label.len == 0) q->label = q->name.name;
        q->name = ds_id(name, q->name.loc);
        q->attrs = w->others;
    }
    keep_shadows(p, &wraps, &f->as.func_decl.body, &f->as.func_decl.body_count, f->loc);
    prepend_stmts(p, &before, &f->as.func_decl.body, &f->as.func_decl.body_count);
}

/* ---- Parameters of closures ---- */

/* The text of a type that can be the name of an attribute; NULL if it is not that simple. */
static bool type_text(const AstType *t, char *out, size_t cap, size_t *len) {
    #define PUT(s, n) \
        do { \
            if (out && *len + (n) <= cap) memcpy(out + *len, (s), (n)); \
            *len += (n); \
        } while (0)
    switch (t->kind) {
        case TYPE_NAMED:
            if (t->as.named.base) {
                if (!type_text(t->as.named.base, out, cap, len)) return false;
                PUT(".", 1);
            }
            PUT(t->as.named.name.name.ptr, t->as.named.name.name.len);
            for (uint32_t i = 0; i < t->as.named.generic_arg_count; i++) {
                if (i == 0) PUT("<", 1);
                else PUT(", ", 2);
                if (!type_text(t->as.named.generic_args[i], out, cap, len)) return false;
            }
            if (t->as.named.generic_arg_count > 0) PUT(">", 1);
            return true;
        case TYPE_OPTIONAL:
            if (!type_text(t->as.unary.inner, out, cap, len)) return false;
            PUT("?", 1);
            return true;
        case TYPE_ARRAY:
            PUT("[", 1);
            if (!type_text(t->as.unary.inner, out, cap, len)) return false;
            PUT("]", 1);
            return true;
        case TYPE_DICT:
            PUT("[", 1);
            if (!type_text(t->as.dict.key, out, cap, len)) return false;
            PUT(": ", 2);
            if (!type_text(t->as.dict.value, out, cap, len)) return false;
            PUT("]", 1);
            return true;
        default: return false;
    }
    #undef PUT
}

static bool attr_for_type(DsCtx *c, const AstType *t, SrcLoc loc, AstAttr *out) {
    size_t len = 0, cap;
    if (t->kind != TYPE_NAMED || !type_text(t, NULL, 0, &len)) return false;
    cap = len;
    char *text = (char *)arena_alloc(c->arena, cap + 1, 1);
    text[0] = '@';
    len = 0;
    if (!type_text(t, text + 1, cap, &len)) return false;
    *out = (AstAttr){ .name = sv_make(text, (uint32_t)cap + 1), .raw_args = sv_empty(), .loc = loc };
    return true;
}

/* `{ $x in ... }`: the closure is given a projection, and the type of the parameter is the wrapper. */
static Wrap *read_projected_param(Pass *p, const AstClosureParam *q, AstIdent name, AstType *type) {
    AstAttrList attrs = {0};
    AstAttr attr;
    int written = q->attrs.count > 0 ? count_wrappers(p, &q->attrs) : 0;
    if (written < 0) return NULL;
    if (written > 0) attrs = q->attrs;
    else if (attr_for_type(p->c, type, name.loc, &attr)) add_attr(p->c, &attrs, attr);
    if (attrs.count != 1 || (written == 0 && q->attrs.count > 0)) {
        refuse(p, name.loc, "the wrapper of a closure parameter with `$` is not clear");
        return NULL;
    }
    Wrap *w = ARENA_ALLOC(p->c->arena, Wrap);
    w->loc = name.loc;
    w->where = IN_PARAM;
    set_names(p->c, w, (AstIdent){ .name = sv_make(name.name.ptr + 1, name.name.len - 1), .loc = name.loc });
    if (count_wrappers(p, &attrs) != 1) {
        if (p->ok) refuse(p, name.loc, "the type of a closure parameter with `$` is no property wrapper");
        return NULL;
    }
    if (!find_levels(p, w, &attrs, 1)) return NULL;
    Level *l = &w->levels[0];
    if (!l->w->has_init_projected || !l->w->has_projected || l->attr->has_args) {
        refuse(p, name.loc, "a closure parameter with `$` whose wrapper has no init(projectedValue:)");
        return NULL;
    }
    /* What the closure is given is the projection. Only if that is the wrapper itself is its type known. */
    l->type = is_spelled_in_full(l->w) ? ds_clone_type(p->c, l->w->type) : ds_clone_type(p->c, type);
    const AstType *projection = type_in(p->c, l->w, l->type, l->w->projected_type);
    if (!projection || !same_type(projection, type)) {
        refuse(p, name.loc, "the type of a closure parameter with `$` does not say which wrapper it is of");
        return NULL;
    }
    w->value_type = type_in(p->c, l->w, l->type, l->w->wrapped_type);
    if (!w->value_type) {
        refuse(p, name.loc, "the type of a wrapped closure parameter is not known");
        return NULL;
    }
    return find_actors(p, w) ? w : NULL;
}

static Wrap *read_closure_param(Pass *p, const AstClosureParam *q, AstIdent name, AstType *type) {
    int wrappers = count_wrappers(p, &q->attrs);
    if (wrappers <= 0) return NULL;
    AstParam param = { .attrs = q->attrs, .name = name, .type = type, .is_variadic = q->is_variadic };
    Wrap *w = read_param(p, &param, (uint32_t)wrappers);
    /* In a closure the wrapper always belongs to its type, which demands init(projectedValue:). */
    if (w && (!w->levels[0].w->has_init_projected || w->levels[0].attr->has_args || w->others.count > 0)) {
        refuse(p, name.loc, "a wrapped closure parameter whose wrapper has arguments or no init(projectedValue:)");
        return NULL;
    }
    return w;
}

static AstIdent closure_param_name(const AstClosureParam *q) {
    return q->second_name.name.len > 0 ? q->second_name : q->first_name;
}

static bool is_projected_name(AstIdent name) {
    return name.name.len > 1 && name.name.ptr[0] == '$' && !sv_starts_with_cstr(name.name, "$__") &&
           !(name.name.ptr[1] >= '0' && name.name.ptr[1] <= '9');
}

static void rewrite_closure_params(Pass *p, AstExpr *e) {
    uint32_t count = e->as.closure.param_count;
    bool any = false;
    for (uint32_t i = 0; i < count; i++) {
        const AstClosureParam *q = &e->as.closure.params[i];
        int wrappers = q->attrs.count > 0 ? count_wrappers(p, &q->attrs) : 0;
        if (wrappers < 0) return;
        any |= wrappers > 0 || is_projected_name(closure_param_name(q));
    }
    if (!any) return;
    const DsFacts *f = p->c->facts;
    const AstType *type = f->expr_type ? f->expr_type(f->ctx, e) : NULL;
    while (type && type->kind == TYPE_ATTRIBUTED) type = type->as.attributed.inner;
    if (type && (type->kind != TYPE_FUNC || type->as.func.param_count != count)) type = NULL;
    const AstType *ret = e->as.closure.ret_type ? e->as.closure.ret_type : type ? type->as.func.ret_type : NULL;
    if (e->as.closure.body_count == 1 && !ret) {
        refuse(p, e->loc, "what a closure with a wrapped parameter returns is not known");
        return;
    }
    DsVec wraps = {0}, before = {0};
    for (uint32_t i = 0; i < count; i++) {
        const AstClosureParam *q = &e->as.closure.params[i];
        AstIdent name = closure_param_name(q);
        bool projected = is_projected_name(name);
        if (!projected && (q->attrs.count == 0 || count_wrappers(p, &q->attrs) == 0)) {
            ds_push(p->c, &wraps, NULL);
            continue;
        }
        AstType *t = q->type ? q->type : type ? type->as.func.params[i] : NULL;
        if (!t) {
            refuse(p, name.loc, "the type of a wrapped closure parameter is not known");
            return;
        }
        Wrap *w = projected ? read_projected_param(p, q, name, t) : read_closure_param(p, q, name, t);
        if (!w) return;
        ds_push(p->c, &wraps, w);
    }
    if (ret && !is_void_type(ret) && !say_return(p, e->as.closure.body, e->as.closure.body_count, e->loc)) return;
    for (uint32_t i = 0; i < count; i++) {
        Wrap *w = (Wrap *)wraps.items[i];
        if (!w) continue;
        AstClosureParam *q = &e->as.closure.params[i];
        StrView name = ds_fresh(p->c, "param");
        AstExpr *arg = ds_ident(p->c, name, w->loc);
        AstExpr *storage = is_projected_name(closure_param_name(q))
                               ? ds_call1(p->c, ds_type_expr(p->c, ds_clone_type(p->c, w->levels[0].type), w->loc),
                                          "projectedValue", arg, w->loc)
                               : wrapped_value(p->c, w, arg, w->loc);
        if (!add_param_decls(p, w, storage, &before)) return;
        AstIdent *slot = q->second_name.name.len > 0 ? &q->second_name : &q->first_name;
        *slot = ds_id(name, slot->loc);
        q->attrs = (AstAttrList){0};
    }
    keep_shadows(p, &wraps, &e->as.closure.body, &e->as.closure.body_count, e->loc);
    prepend_stmts(p, &before, &e->as.closure.body, &e->as.closure.body_count);
}

/* ==== The walk ====
 *
 * Everything is rewritten after what is inside it, so that copies of an expression are copies of the result. */

static DsWalk note_decl(void *ctx, AstDecl **slot, const DsScope *scope) {
    (void)scope;
    Pass *p = (Pass *)ctx;
    AstDeclKind k = (*slot)->kind;
    if (k == DECL_FUNC) ds_push(p->c, &p->funcs, *slot);
    if (k == DECL_TYPEALIAS || (is_type_kind(k) && k != DECL_EXTENSION)) ds_push(p->c, &p->nominals, *slot);
    return DS_GO;
}

static void rewrite_accessor_bodies(Pass *p, AstAccessor *accessors, uint32_t count) {
    for (uint32_t i = 0; i < count; i++) rewrite_stmts(p, &accessors[i].body, &accessors[i].body_count);
}

static void leave_decl(void *ctx, AstDecl **slot, const DsScope *scope) {
    Pass *p = (Pass *)ctx;
    AstDecl *d = *slot;
    switch (d->kind) {
        case DECL_STRUCT: case DECL_CLASS: case DECL_ACTOR: case DECL_ENUM: case DECL_PROTOCOL: case DECL_EXTENSION:
            rewrite_type(p, d, scope);
            return;
        case DECL_FUNC: case DECL_INIT: case DECL_DEINIT: case DECL_SUBSCRIPT:
            rewrite_stmts(p, &d->as.func_decl.body, &d->as.func_decl.body_count);
            rewrite_accessor_bodies(p, d->as.func_decl.accessors, d->as.func_decl.accessor_count);
            rewrite_params(p, d, scope);
            return;
        case DECL_VAR: case DECL_LET:
            for (uint32_t i = 0; i < d->as.var_decl.binding_count; i++) {
                rewrite_accessor_bodies(p, d->as.var_decl.bindings[i].accessors, d->as.var_decl.bindings[i].accessor_count);
            }
            if (!scope && d->attrs.count > 0 && count_wrappers(p, &d->attrs) > 0) {
                refuse(p, d->loc, "a property wrapper in top-level code");
            }
            return;
        case DECL_ENUM_CASE:
            for (uint32_t i = 0; i < d->as.enum_case.elem_count; i++) {
                const AstEnumCaseElem *el = &d->as.enum_case.elems[i];
                if (has_wrapped_params(p, el->assoc_params, el->assoc_count)) {
                    refuse(p, d->loc, "a property wrapper in an enum case");
                }
            }
            return;
        case DECL_IF_CONFIG: rewrite_clauses(p, d->as.if_config.clauses, d->as.if_config.clause_count); return;
        default: return;
    }
}

static void leave_stmt(void *ctx, AstStmt **slot, const DsScope *scope) {
    (void)scope;
    Pass *p = (Pass *)ctx;
    AstStmt *s = *slot;
    switch (s->kind) {
        case STMT_DEFER: rewrite_stmts(p, &s->as.block.body, &s->as.block.body_count); return;
        case STMT_IF: case STMT_GUARD:
            rewrite_stmts(p, &s->as.if_stmt.then_body, &s->as.if_stmt.then_count);
            rewrite_stmts(p, &s->as.if_stmt.else_body, &s->as.if_stmt.else_count);
            return;
        case STMT_SWITCH:
            for (uint32_t i = 0; i < s->as.switch_stmt.case_count; i++) {
                AstSwitchCase *sc = &s->as.switch_stmt.cases[i];
                if (sc->if_config_count > 0) rewrite_clauses(p, sc->if_config, sc->if_config_count);
                else if (!sc->directive) rewrite_stmts(p, &sc->stmts, &sc->stmt_count);
            }
            return;
        case STMT_FOR_IN: rewrite_stmts(p, &s->as.for_in.body, &s->as.for_in.body_count); return;
        case STMT_WHILE: rewrite_stmts(p, &s->as.while_stmt.body, &s->as.while_stmt.body_count); return;
        case STMT_REPEAT_WHILE: rewrite_stmts(p, &s->as.repeat_while.body, &s->as.repeat_while.body_count); return;
        case STMT_DO:
            rewrite_stmts(p, &s->as.do_stmt.body, &s->as.do_stmt.body_count);
            for (uint32_t i = 0; i < s->as.do_stmt.catch_count; i++) {
                rewrite_stmts(p, &s->as.do_stmt.catches[i].body, &s->as.do_stmt.catches[i].body_count);
            }
            return;
        case STMT_IF_CONFIG: rewrite_clauses(p, s->as.if_config.clauses, s->as.if_config.clause_count); return;
        default: return;
    }
}

static void leave_expr(void *ctx, AstExpr **slot, const DsScope *scope) {
    (void)scope;
    Pass *p = (Pass *)ctx;
    AstExpr *e = *slot;
    if (e->kind != EXPR_CLOSURE) return;
    rewrite_stmts(p, &e->as.closure.body, &e->as.closure.body_count);
    rewrite_closure_params(p, e);
}

bool ds_property_wrappers(DsCtx *c, SourceFile *sf) {
    Pass p = { .c = c, .sf = sf, .ok = true };
    DsVisitor names = { .ctx = &p, .decl = note_decl };
    ds_walk_file(&names, sf);
    DsVisitor v = { .ctx = &p, .leave_decl = leave_decl, .leave_stmt = leave_stmt, .leave_expr = leave_expr };
    ds_walk_file(&v, sf);
    rewrite_extension_inits(&p);
    return p.ok;
}
