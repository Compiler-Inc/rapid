/*
 * world.h: a small answer to the questions of dcl.h, for the tests of ty_*.c only. It works on the parser's tree of two
 * sources, a library module `Swift` and the module `M`, and knows types, protocols, extensions, signatures and
 * associated types.
 *
 * Everything here is weak. When the real dcl_*.c are there, world_open has to call dcl_add_prelude and dcl_add_source
 * instead, and the rest of this file goes away.
 */
#ifndef RAPIDC_P02_WORLD_H
#define RAPIDC_P02_WORLD_H

#include "dcl.h"
#include "parser.h"
#include "ty_table.h"
#include <stdio.h>
#include <stdlib.h>

#define WEAK __attribute__((weak))

typedef ONE_VEC(GenReq) WReqs;
typedef ONE_VEC(const Dcl *) WList;
typedef struct WPending { const AstType *l, *r; bool same; const Ty *subject; const Dcl *scope; } WPending;

typedef struct WDcl {
    Dcl d;                          /* first */
    WList members, extensions;
    const AstGenericClause *generics;
    const AstWhereClause *where;
    AstType *const *inherits;
    uint32_t inherit_count;
    ONE_VEC(const AstType *) somes; /* `some P` among the parameters */
    WReqs reqs;                     /* protocol: what it demands; else: all requirements of the signature */
    ONE_VEC(GenParam) params;
    ONE_VEC(uint32_t) counts;
    int reqs_state, sig_state, conf_state;      /* 0 new, 1 busy, 2 done, 3 failed */
    const GenSig *sig;
    ONE_VEC(DclConf *) confs;
    const Ty *type;                 /* of an implicit typealias */
    const AstEnumCaseElem *the_case;
    const AstType *written;         /* of a variable */
} WDcl;

typedef struct World {
    OneCx *cx;
    const Dcl *swift, *module;
    WList all;
    const Dcl *known[DCL_K_COUNT];
    uint8_t known_done[DCL_K_COUNT];
} World;
static World world;

static WDcl *w_of(const Dcl *d) { return (WDcl *)(uintptr_t)d; }
static Arena *w_arena(void) { return world.cx->module->arena; }

/* ---- Entering ---- */

static bool w_has(const AstAttrList *attrs, const char *name) {
    for (uint32_t i = 0; i < attrs->count; i++)
        if (sv_eq_cstr(attrs->items[i].name, name) ||
            (attrs->items[i].name.len && sv_eq_cstr(sv_make(attrs->items[i].name.ptr + 1, attrs->items[i].name.len - 1), name)))
            return true;
    return false;
}

static WDcl *w_new(DclKind kind, StrView name, const Dcl *parent, const AstDecl *ast, SrcLoc loc) {
    WDcl *w = ONE_NEW(w_arena(), WDcl);
    w->d = (Dcl){.kind = kind, .name = name, .parent = parent, .ast = ast, .loc = loc, .access = DCL_PUBLIC,
                 .id = world.all.count};
    *ONE_PUSH(w_arena(), &world.all) = &w->d;
    if (parent) *ONE_PUSH(w_arena(), &w_of(parent)->members) = &w->d;
    return w;
}

static bool w_suppresses(AstType *const *types, uint32_t count, const char *name) {
    for (uint32_t i = 0; i < count; i++) {
        const AstType *t = types[i];
        if (t->kind == TYPE_COMPOSITION && w_suppresses(t->as.comp.types, t->as.comp.type_count, name)) return true;
        if (t->kind == TYPE_SUPPRESSED && t->as.unary.inner->kind == TYPE_NAMED &&
            sv_eq_cstr(t->as.unary.inner->as.named.name.name, name))
            return true;
    }
    return false;
}

static void w_find_somes(WDcl *w, const AstType *t) {
    if (!t) return;
    switch (t->kind) {
    case TYPE_OPAQUE: *ONE_PUSH(w_arena(), &w->somes) = t; break;
    case TYPE_OPTIONAL: case TYPE_ARRAY: case TYPE_PACK_EXPANSION: w_find_somes(w, t->as.unary.inner); break;
    case TYPE_ATTRIBUTED: w_find_somes(w, t->as.attributed.inner); break;
    default: break;
    }
}

static void w_enter(const AstDecl *a, const Dcl *parent);

static void w_enter_type(const AstDecl *a, const Dcl *parent, DclKind kind) {
    WDcl *w = w_new(kind, a->as.type_decl.name.name, parent, a, a->as.type_decl.name.loc);
    if (kind == DCL_PROTOCOL && w_has(&a->attrs, "_marker")) w->d.flags |= DCL_F_MARKER;
    if (w_has(&a->attrs, "objc")) w->d.flags |= DCL_F_OBJC;
    if (kind != DCL_EXTENSION && kind != DCL_PROTOCOL) {
        if (w_suppresses(a->as.type_decl.inherits, a->as.type_decl.inherit_count, "Copyable")) w->d.flags |= DCL_F_NONCOPYABLE;
        if (w_suppresses(a->as.type_decl.inherits, a->as.type_decl.inherit_count, "Escapable")) w->d.flags |= DCL_F_NONESCAPABLE;
    }
    if (kind != DCL_PROTOCOL) w->generics = &a->as.type_decl.generics;
    w->where = &a->as.type_decl.where_clause;
    w->inherits = a->as.type_decl.inherits;
    w->inherit_count = a->as.type_decl.inherit_count;
    for (uint32_t i = 0; i < a->as.type_decl.member_count; i++) w_enter(a->as.type_decl.members[i], &w->d);
}

static void w_enter_func(const AstDecl *a, const Dcl *parent, DclKind kind) {
    bool named = kind == DCL_FUNC;
    WDcl *w = w_new(kind, named ? a->as.func_decl.name.name : sv_from_cstr(kind == DCL_INIT ? "init" : "subscript"),
                    parent, a, named ? a->as.func_decl.name.loc : a->loc);
    w->generics = &a->as.func_decl.generics;
    w->where = &a->as.func_decl.where_clause;
    for (uint32_t i = 0; i < a->as.func_decl.param_count; i++) w_find_somes(w, a->as.func_decl.params[i].type);
}

static void w_enter(const AstDecl *a, const Dcl *parent) {
    switch (a->kind) {
    case DECL_STRUCT: w_enter_type(a, parent, DCL_STRUCT); break;
    case DECL_CLASS: w_enter_type(a, parent, DCL_CLASS); break;
    case DECL_ACTOR: w_enter_type(a, parent, DCL_ACTOR); break;
    case DECL_ENUM: w_enter_type(a, parent, DCL_ENUM); break;
    case DECL_PROTOCOL: w_enter_type(a, parent, DCL_PROTOCOL); break;
    case DECL_EXTENSION: w_enter_type(a, parent, DCL_EXTENSION); break;
    case DECL_FUNC: w_enter_func(a, parent, DCL_FUNC); break;
    case DECL_INIT: w_enter_func(a, parent, DCL_INIT); break;
    case DECL_SUBSCRIPT: w_enter_func(a, parent, DCL_SUBSCRIPT); break;
    case DECL_TYPEALIAS: case DECL_ASSOCIATEDTYPE: {
        WDcl *w = w_new(a->kind == DECL_TYPEALIAS ? DCL_TYPEALIAS : DCL_ASSOC, a->as.alias_decl.name.name, parent, a,
                        a->as.alias_decl.name.loc);
        w->where = &a->as.alias_decl.where_clause;
        w->inherits = a->as.alias_decl.inherits;
        w->inherit_count = a->as.alias_decl.inherit_count;
        break;
    }
    case DECL_ENUM_CASE:
        for (uint32_t i = 0; i < a->as.enum_case.elem_count; i++) {
            const AstEnumCaseElem *e = &a->as.enum_case.elems[i];
            w_new(DCL_CASE, e->name.name, parent, a, e->name.loc)->the_case = e;
        }
        break;
    case DECL_VAR: case DECL_LET:
        for (uint32_t i = 0; i < a->as.var_decl.binding_count; i++) {
            const AstPatternBinding *b = &a->as.var_decl.bindings[i];
            if (b->pattern->kind == PAT_IDENT)
                w_new(DCL_VAR, b->pattern->as.ident.name, parent, a, b->pattern->loc)->written = b->type;
        }
        break;
    default: break;
    }
}

static const Dcl *w_member(const Dcl *d, StrView name) {
    for (uint32_t i = 0; d && i < w_of(d)->members.count; i++) {
        const Dcl *m = w_of(d)->members.items[i];
        if (sv_eq(m->name, name) && (dcl_is_type(m) || m->kind == DCL_PROTOCOL || m->kind == DCL_TYPEALIAS ||
                                     m->kind == DCL_ASSOC))
            return m;
    }
    return NULL;
}

static const Dcl *w_nominal(const Dcl *d);

/* In the type and all its extensions. */
static const Dcl *w_type_member(const Dcl *d, StrView name) {
    const Dcl *m = w_member(d, name);
    for (uint32_t i = 0; !m && i < w_of(d)->extensions.count; i++) m = w_member(w_of(d)->extensions.items[i], name);
    return m;
}

/* ---- Finding types by their written names ---- */

static bool w_named(const AstType *t, StrView *name) {
    if (!t || t->kind != TYPE_NAMED) return false;
    *name = t->as.named.name.name;
    return true;
}

static const Dcl *w_find(const AstType *t, const Dcl *scope);

static const Dcl *w_find_base(const Dcl *type, StrView name, uint32_t depth) {
    const Dcl *m = w_type_member(type, name);
    const WDcl *w = w_of(type);
    for (uint32_t i = 0; !m && depth < 12 && i < w->inherit_count; i++) {
        const Dcl *base = w_find(w->inherits[i], type->parent);
        if (base && base != type && base->kind != DCL_TYPEALIAS) m = w_find_base(base, name, depth + 1);
    }
    return m;
}

static const Dcl *w_find(const AstType *t, const Dcl *scope) {
    StrView name;
    if (!w_named(t, &name)) return NULL;
    if (t->as.named.base) {
        StrView module;
        const Dcl *base = w_find(t->as.named.base, scope);
        if (!base && w_named(t->as.named.base, &module)) base = sv_eq_cstr(module, "Swift") ? world.swift : world.module;
        return base ? w_find_base(base, name, 0) : NULL;
    }
    for (const Dcl *d = scope; d; d = d->parent) {
        const Dcl *n = d->kind == DCL_EXTENSION ? w_nominal(d) : d;
        const Dcl *m = !n ? NULL : n->kind == DCL_MODULE ? w_member(n, name) : w_find_base(n, name, 0);
        if (m) return m;
    }
    return w_member(world.swift, name);
}

static const Dcl *w_nominal(const Dcl *d) {
    while (d && d->kind != DCL_EXTENSION && !dcl_is_type(d) && d->kind != DCL_PROTOCOL) d = d->parent;
    if (!d || d->kind != DCL_EXTENSION) return d;
    const AstType *t = d->ast->as.type_decl.ext_type;
    if (t->kind == TYPE_OPTIONAL) return w_member(world.swift, sv_from_cstr("Optional"));
    return w_find(t, d->parent);
}

/* ---- Generic parameters in scope ---- */

static bool w_has_params(const Dcl *d) {
    const WDcl *w = w_of(d);
    return d->kind == DCL_PROTOCOL || (w->generics && w->generics->param_count) || w->somes.count;
}

/* The declaration outside whose parameters are visible in `d`; an extension stands for its type. */
static const Dcl *w_outside(const Dcl *d) {
    const Dcl *p = d->parent;
    return p && p->kind == DCL_EXTENSION ? w_nominal(p) : p;
}

static uint32_t w_depth(const Dcl *d) {
    uint32_t n = 0;
    for (d = w_outside(d); d; d = w_outside(d)) n += w_has_params(d);
    return n;
}

static const Ty *w_param(const Dcl *scope, StrView name) {
    for (const Dcl *d = scope && scope->kind == DCL_EXTENSION ? w_nominal(scope) : scope; d; d = w_outside(d)) {
        const AstGenericClause *g = w_of(d)->generics;
        for (uint32_t i = 0; g && i < g->param_count; i++)
            if (sv_eq(g->params[i].name.name, name)) return ty_param(world.cx, w_depth(d), i, g->params[i].is_pack);
    }
    return NULL;
}

/* ---- Associated types by name ---- */

static const Dcl *w_assoc_root(const Dcl *proto, StrView name) {
    const WDcl *w = w_of(proto);
    for (uint32_t i = 0; i < w->inherit_count; i++) {
        const Dcl *base = w_find(w->inherits[i], proto->parent);
        const Dcl *a = base && base->kind == DCL_PROTOCOL ? w_assoc_root(base, name) : NULL;
        if (a) return a;
    }
    const Dcl *own = w_member(proto, name);
    return own && own->kind == DCL_ASSOC ? own : NULL;
}

static void w_proto_facts(const Dcl *proto);
static const Dcl *w_find_assoc(const WReqs *env, const Ty *t, StrView name, uint32_t depth);

/* `subject` says about $0_0 what `t` says about `*base`. */
static bool w_same_steps(const Ty *subject, const Ty *t, const Ty **base) {
    *base = NULL;
    for (; subject->kind == TY_ASSOC; subject = subject->as.assoc.base, t = t->as.assoc.base)
        if (t->kind != TY_ASSOC || !sv_eq(t->as.assoc.assoc->name, subject->as.assoc.assoc->name)) return false;
    *base = t;
    return subject->kind == TY_PARAM;
}

static const Dcl *w_assoc_in(const WReqs *env, const GenReq *r, const Ty *other, StrView name, uint32_t depth) {
    if (r->kind == GEN_CONFORMS) return w_assoc_root(r->proto, name);
    if (r->kind == GEN_SAME_TYPE && other && ty_is_param_like(other)) return w_find_assoc(env, other, name, depth + 1);
    return NULL;
}

typedef struct WOnto { TyMapper map; const Ty *base; } WOnto;
static const Ty *w_onto_leaf(OneCx *cx, TyMapper *m, const Ty *t) {
    if (t->kind == TY_PARAM) return ((const WOnto *)(const void *)m)->base;
    return t->kind == TY_ASSOC ? ty_assoc_raw(cx, w_onto_leaf(cx, m, t->as.assoc.base), t->as.assoc.assoc) : NULL;
}
static const Ty *w_onto(const Ty *t, const Ty *base) {
    WOnto m = {.map = {.leaf = w_onto_leaf, .mask = TY_HAS_PARAM | TY_HAS_ASSOC}, .base = base};
    return ty_map(world.cx, &m.map, t);
}

static bool w_inherits(const Dcl *p, const Dcl *base);

/* What the protocols of `base` say about `t`, which is an associated type of it. */
static const Dcl *w_assoc_through(const WReqs *env, const Ty *base, const Ty *t, StrView name, uint32_t depth) {
    for (uint32_t i = 0; i < world.all.count; i++) {
        const Dcl *p = world.all.items[i];
        if (p->kind != DCL_PROTOCOL || !w_of(p)->reqs_state) continue;
        const WReqs *reqs = &w_of(p)->reqs;
        bool conforms = false;
        for (uint32_t k = 0; k < env->count && !conforms; k++)
            conforms = env->items[k].kind == GEN_CONFORMS && env->items[k].subject == base && w_inherits(env->items[k].proto, p);
        for (uint32_t k = 0; conforms && k < reqs->count; k++) {
            const Ty *at;
            const GenReq *r = &reqs->items[k];
            if (!r->subject) continue;
            if (w_same_steps(r->subject, t, &at) && at == base) {
                const Dcl *a = w_assoc_in(env, r, r->type ? w_onto(r->type, base) : NULL, name, depth);
                if (a) return a;
            }
        }
    }
    return NULL;
}

/* Which conformances of `t`, and of what it is an associated type of, follow from those in `env`. */
static void w_add_followers(WReqs *env, const Ty *t) {
    if (t->kind == TY_ASSOC) w_add_followers(env, t->as.assoc.base);
    for (uint32_t i = 0; i < env->count; i++) {
        GenReq known = env->items[i];
        if (known.kind != GEN_CONFORMS || !w_of(known.proto)->reqs_state) continue;
        const WReqs *reqs = &w_of(known.proto)->reqs;
        for (uint32_t k = 0; k < reqs->count; k++) {
            GenReq r = reqs->items[k];
            const Ty *at;
            if (r.kind != GEN_CONFORMS || !r.subject) continue;
            if (r.subject->kind == TY_PARAM ? known.subject != t : !w_same_steps(r.subject, t, &at) || at != known.subject)
                continue;
            r.subject = t;
            bool there = false;
            for (uint32_t n = 0; n < env->count; n++) there |= env->items[n].subject == t && env->items[n].proto == r.proto;
            if (!there) *ONE_PUSH(w_arena(), env) = r;
        }
    }
}

/* `env` holds the requirements that are known by now. */
static const Dcl *w_find_assoc(const WReqs *env, const Ty *t, StrView name, uint32_t depth) {
    if (depth > 5) return NULL;
    for (uint32_t i = 0; i < env->count; i++) {
        const GenReq *r = &env->items[i];
        const Dcl *a = r->subject == t ? w_assoc_in(env, r, r->type, name, depth) : NULL;
        if (!a && r->kind == GEN_SAME_TYPE && r->type == t) a = w_assoc_in(env, r, r->subject, name, depth);
        if (a) return a;
    }
    /* Whatever a protocol demands of its associated types holds here too; try the bases from the nearest one on. */
    WReqs more = {0};
    for (const Ty *b = t; b->kind == TY_ASSOC; b = b->as.assoc.base) {
        const Dcl *a = w_assoc_through(env, b->as.assoc.base, t, name, depth);
        if (a) return a;
    }
    if (t->kind != TY_ASSOC || depth > 3) return NULL;
    for (uint32_t i = 0; i < env->count; i++) *ONE_PUSH(w_arena(), &more) = env->items[i];
    w_add_followers(&more, t->as.assoc.base);
    return more.count > env->count ? w_find_assoc(&more, t, name, depth + 1) : NULL;
}

/* ---- Types ---- */

/* NULL: not known yet. */
static const Ty *w_type(const AstType *t, const Dcl *scope, const WReqs *env);

static const Ty *w_self_type(const Dcl *d) {
    OneCx *cx = world.cx;
    if (d->kind == DCL_PROTOCOL) return ty_param(cx, 0, 0, false);
    TyVec args = {0};
    uint32_t depth = w_depth(d) + w_has_params(d);
    for (const Dcl *o = d; o; o = w_outside(o)) {
        if (!w_has_params(o)) continue;
        TyVec inner = args;
        memset(&args, 0, sizeof args);
        depth--;
        for (uint32_t i = 0; i < w_of(o)->generics->param_count; i++) {
            const Ty *p = ty_param(cx, depth, i, w_of(o)->generics->params[i].is_pack);
            if (w_of(o)->generics->params[i].is_pack) {
                p = ty_pack_expansion(cx, p);
                p = ty_pack(cx, &p, 1);
            }
            *ONE_PUSH(w_arena(), &args) = p;
        }
        for (uint32_t i = 0; i < inner.count; i++) *ONE_PUSH(w_arena(), &args) = inner.items[i];
    }
    return ty_nominal(cx, d, args.items, args.count);
}

/* The written arguments, a pack made of what is left over for `each`. */
static bool w_args(const Dcl *d, const AstType *t, const Dcl *scope, const WReqs *env, TyVec *out) {
    const AstGenericClause *g = w_of(d)->generics;
    uint32_t n = t->as.named.generic_arg_count, at = 0;
    for (uint32_t i = 0; g && i < g->param_count; i++) {
        TyVec elems = {0};
        uint32_t take = g->params[i].is_pack ? n - at - (g->param_count - i - 1) : 1;
        for (; take--; at++) {
            const Ty *a = at < n ? w_type(t->as.named.generic_args[at], scope, env) : NULL;
            if (!a) return false;
            *ONE_PUSH(w_arena(), &elems) = a;
        }
        *ONE_PUSH(w_arena(), out) = g->params[i].is_pack ? ty_pack(world.cx, elems.items, elems.count) : elems.items[0];
    }
    return true;
}

static const Ty *w_of_decl(const Dcl *m, const Ty *base, const AstType *t, const Dcl *scope, const WReqs *env) {
    OneCx *cx = world.cx;
    if (m->kind == DCL_TYPEALIAS) {
        const Ty *r = m->ast ? w_type(m->ast->as.alias_decl.aliased_type, m, env) : w_of(m)->type;
        const Dcl *n = w_nominal(m->parent);
        const GenSig *sig = NULL;
        if (!r || !base || !n || !dcl_sig(cx, n, &sig) || !sig || base->kind != TY_NOMINAL) return r;
        return ty_subst_types_in(cx, r, sig, base->as.nominal.args, NULL);
    }
    if (m->kind == DCL_ASSOC) return ty_assoc_raw(cx, ty_param(cx, 0, 0, false), w_assoc_root(m->parent, m->name));
    if (m->kind == DCL_PROTOCOL) return ty_exist(cx, &m, 1, NULL, false, NULL, 0);
    TyVec args = {0};
    const Dcl *outer = w_outside(m);
    if (!t->as.named.generic_arg_count && w_has_params(m)) {
        for (const Dcl *s = scope; s; s = s->parent)
            if (w_nominal(s) == m) return w_self_type(m);
        return NULL;
    }
    if (base && base->kind == TY_NOMINAL)
        for (uint32_t i = 0; i < base->as.nominal.arg_count; i++) *ONE_PUSH(w_arena(), &args) = base->as.nominal.args[i];
    else if (outer && dcl_is_type(outer)) {
        const Ty *o = w_self_type(outer);
        for (uint32_t i = 0; i < o->as.nominal.arg_count; i++) *ONE_PUSH(w_arena(), &args) = o->as.nominal.args[i];
    }
    return w_args(m, t, scope, env, &args) ? ty_nominal(cx, m, args.items, args.count) : NULL;
}

static const Ty *w_named_type(const AstType *t, const Dcl *scope, const WReqs *env) {
    OneCx *cx = world.cx;
    StrView name = t->as.named.name.name;
    if (!t->as.named.base) {
        const Ty *p = w_param(scope, name);
        if (p) return p;
        if (sv_eq_cstr(name, "Self")) return w_self_type(w_nominal(scope));
        if (sv_eq_cstr(name, "AnyObject")) return ty_exist(cx, NULL, 0, NULL, true, NULL, 0);
        const Dcl *m = w_find(t, scope);
        return m ? w_of_decl(m, NULL, t, scope, env) : NULL;
    }
    const Dcl *base_decl = t->as.named.base->kind == TYPE_NAMED && !w_param(scope, t->as.named.base->as.named.name.name)
                               ? w_find(t->as.named.base, scope) : NULL;
    const Ty *base = w_type(t->as.named.base, scope, env);
    if (!base && !base_decl) {
        const Dcl *m = w_find(t, scope);
        return m && !dcl_is_type(m->parent) ? w_of_decl(m, NULL, t, scope, env) : NULL;
    }
    if (!base) {
        const Dcl *m = w_find_base(base_decl, name, 0);
        return m ? w_of_decl(m, NULL, t, scope, env) : NULL;
    }
    if (ty_is_param_like(base)) {
        const Dcl *a = w_find_assoc(env, base, name, 0);
        if (a) return ty_assoc_raw(cx, base, a);
        for (uint32_t i = 0; i < env->count && !ty_decl(base); i++)
            if (env->items[i].kind == GEN_SUPERCLASS && env->items[i].subject == base) base = env->items[i].type;
        if (!ty_decl(base)) return NULL;
    }
    const Dcl *m = ty_decl(base) ? w_find_base(ty_decl(base), name, 0) : NULL;
    return m && m->kind != DCL_ASSOC ? w_of_decl(m, base, t, scope, env) : NULL;
}

static const Ty *w_tuple_type(const AstType *t, const Dcl *scope, const WReqs *env) {
    ONE_VEC(TyElem) elems = {0};
    for (uint32_t i = 0; i < t->as.tuple.elem_count; i++) {
        TyElem e = {t->as.tuple.elems[i].label, w_type(t->as.tuple.elems[i].type, scope, env)};
        if (!e.type) return NULL;
        *ONE_PUSH(w_arena(), &elems) = e;
    }
    return ty_tuple(world.cx, elems.items, elems.count);
}

static const Ty *w_func_type(const AstType *t, const Dcl *scope, const WReqs *env) {
    ONE_VEC(TyParam) params = {0};
    TyFunc f = {.escaping = true, .async = t->as.func.is_async};
    for (uint32_t i = 0; i < t->as.func.param_count; i++) {
        TyParam p = {.type = w_type(t->as.func.params[i], scope, env)};
        if (!p.type) return NULL;
        *ONE_PUSH(w_arena(), &params) = p;
    }
    f.params = params.items;
    f.param_count = params.count;
    f.result = t->as.func.ret_type ? w_type(t->as.func.ret_type, scope, env) : ty_void(world.cx);
    return f.result ? ty_func(world.cx, &f) : NULL;
}

static const Ty *w_library(const char *name, const Ty *const *args, uint32_t count) {
    const Dcl *d = w_member(world.swift, sv_from_cstr(name));
    for (uint32_t i = 0; i < count; i++)
        if (!args[i]) return NULL;
    return d ? ty_nominal(world.cx, d, args, count) : NULL;
}

static const Ty *w_type(const AstType *t, const Dcl *scope, const WReqs *env) {
    OneCx *cx = world.cx;
    const Ty *a[2];
    static const WReqs none = {0};
    if (!env) env = &none;
    if (!t) return NULL;
    switch (t->kind) {
    case TYPE_NAMED: {
        StrView n = t->as.named.name.name;
        if (n.len && ((n.ptr[0] >= '0' && n.ptr[0] <= '9') || n.ptr[0] == '-')) {
            char text[32];
            snprintf(text, sizeof text, "%.*s", (int)n.len, n.ptr);
            return ty_integer(cx, atoll(text));
        }
        return w_named_type(t, scope, env);
    }
    case TYPE_OPTIONAL: case TYPE_IUO: a[0] = w_type(t->as.unary.inner, scope, env); return w_library("Optional", a, 1);
    case TYPE_ARRAY: a[0] = w_type(t->as.unary.inner, scope, env); return w_library("Array", a, 1);
    case TYPE_DICT:
        a[0] = w_type(t->as.dict.key, scope, env);
        a[1] = w_type(t->as.dict.value, scope, env);
        return w_library("Dictionary", a, 2);
    case TYPE_TUPLE: return w_tuple_type(t, scope, env);
    case TYPE_FUNC: return w_func_type(t, scope, env);
    case TYPE_ATTRIBUTED: return w_type(t->as.attributed.inner, scope, env);
    case TYPE_METATYPE: a[0] = w_type(t->as.metatype.base, scope, env); return a[0] ? ty_metatype(cx, a[0]) : NULL;
    case TYPE_PACK_EXPANSION: a[0] = w_type(t->as.unary.inner, scope, env); return a[0] ? ty_pack_expansion(cx, a[0]) : NULL;
    case TYPE_PACK_ELEMENT: case TYPE_EXISTENTIAL: return w_type(t->as.unary.inner, scope, env);
    case TYPE_SELF: return w_self_type(w_nominal(scope));
    case TYPE_ANY: return ty_exist(cx, NULL, 0, NULL, false, NULL, 0);
    default: return NULL;
    }
}

/* ---- Requirements ---- */

static void w_add(WReqs *out, GenReq r) { *ONE_PUSH(w_arena(), out) = r; }

static void w_infer(WReqs *out, const Ty *t);
typedef struct WInfer { TyMapper map; WReqs *out; const Ty *first; } WInfer;

static const Ty *w_infer_shape(OneCx *cx, TyMapper *m, const Ty *t) {
    WInfer *f = (WInfer *)(void *)m;
    (void)cx;
    if (t->kind == TY_PACK_EXPANSION) return t;
    const Ty *h = ty_head(t);
    if (h->kind != TY_PARAM || !h->as.param.is_pack) return NULL;
    if (f->first && f->first != h) w_add(f->out, (GenReq){.kind = GEN_SAME_SHAPE, .subject = f->first, .type = h});
    f->first = h;
    return t;
}

static const Ty *w_infer_leaf(OneCx *cx, TyMapper *m, const Ty *t) {
    WInfer *f = (WInfer *)(void *)m;
    if (t->kind == TY_PACK_EXPANSION) {
        WInfer s = {.map = {.leaf = w_infer_shape, .mask = TY_HAS_PACK}, .out = f->out};
        ty_map(cx, &s.map, t->as.inner);
    }
    const GenSig *sig;
    if (t->kind != TY_NOMINAL || !dcl_sig(cx, t->as.nominal.decl, &sig) || !sig) return NULL;
    for (uint32_t i = 0; i < sig->req_count; i++) {
        GenReq r = sig->reqs[i];
        r.subject = ty_subst_types_in(cx, r.subject, sig, t->as.nominal.args, NULL);
        if (r.type) r.type = ty_subst_types_in(cx, r.type, sig, t->as.nominal.args, NULL);
        if (ty_known(r.subject) && ty_is_param_like(r.subject)) w_add(f->out, r);
    }
    return NULL;
}

/* `Dictionary<T, U>` in an interface says that T is Hashable. */
static void w_infer(WReqs *out, const Ty *t) {
    WInfer m = {.map = {.leaf = w_infer_leaf, .mask = TY_HAS_PARAM}, .out = out};
    if (t) ty_map(world.cx, &m.map, t);
}

/* `subject: bound`. False: something in it is not known yet. */
static bool w_bound(WReqs *out, const Ty *subject, const AstType *t, const Dcl *scope, const WReqs *env) {
    if (t->kind == TYPE_COMPOSITION) {
        bool all = true;
        for (uint32_t i = 0; i < t->as.comp.type_count; i++) all &= w_bound(out, subject, t->as.comp.types[i], scope, env);
        return all;
    }
    if (t->kind == TYPE_OPAQUE || t->kind == TYPE_EXISTENTIAL) return w_bound(out, subject, t->as.unary.inner, scope, env);
    if (t->kind == TYPE_ANY) return true;
    bool inverse = t->kind == TYPE_SUPPRESSED;
    if (inverse) t = t->as.unary.inner;
    StrView name;
    if (w_named(t, &name) && sv_eq_cstr(name, "AnyObject")) {
        w_add(out, (GenReq){.kind = GEN_ANY_OBJECT, .subject = subject});
        return true;
    }
    const Dcl *d = w_find(t, scope);
    if (d && d->kind == DCL_TYPEALIAS) return w_bound(out, subject, d->ast->as.alias_decl.aliased_type, d, env);
    if (!d) return false;
    if (d->kind != DCL_PROTOCOL) {
        GenReq r = {.kind = GEN_SUPERCLASS, .subject = subject, .type = w_type(t, scope, env)};
        if (d->kind != DCL_CLASS) r.kind = GEN_SAME_TYPE;       /* `let N: Int` */
        if (r.type && r.kind == GEN_SUPERCLASS) w_add(out, r);
        return r.type != NULL;
    }
    w_add(out, (GenReq){.kind = inverse ? GEN_INVERSE : GEN_CONFORMS, .subject = subject, .proto = d});
    w_proto_facts(d);
    const AstGenericClause *g = &d->ast->as.type_decl.generics;
    for (uint32_t i = 0; i < t->as.named.generic_arg_count && i < g->param_count; i++) {
        const Dcl *a = w_assoc_root(d, g->params[i].name.name);
        GenReq r = {.kind = GEN_SAME_TYPE, .subject = a ? ty_assoc_raw(world.cx, subject, a) : NULL,
                    .type = w_type(t->as.named.generic_args[i], scope, env)};
        if (!r.subject || !r.type) return false;
        w_add(out, r);
    }
    return true;
}

static const AstType *w_unwrap(const AstType *t) {
    while (t && t->kind == TYPE_PACK_EXPANSION) t = t->as.unary.inner;
    return t;
}

typedef ONE_VEC(WPending) WPendings;

static void w_wait_where(WPendings *p, const AstWhereClause *c, const Dcl *scope) {
    for (uint32_t i = 0; c && i < c->req_count; i++)
        *ONE_PUSH(w_arena(), p) = (WPending){.l = w_unwrap(c->reqs[i].lhs), .r = w_unwrap(c->reqs[i].rhs),
                                             .same = c->reqs[i].kind == REQ_SAME_TYPE, .scope = scope};
}

static bool w_settle_one(WReqs *out, const WPending *p) {
    const Ty *l = p->subject ? p->subject : w_type(p->l, p->scope, out);
    if (!l) return false;
    if (!p->same) return w_bound(out, l, p->r, p->scope, out);
    const Ty *r = w_type(p->r, p->scope, out);
    if (!r) return false;
    bool swap = !ty_is_param_like(l);
    w_add(out, (GenReq){.kind = GEN_SAME_TYPE, .subject = swap ? r : l, .type = swap ? l : r});
    w_infer(out, l);
    w_infer(out, r);
    return true;
}

/* Again and again: `T.A.B: P` can be read once `T.A: Q` is known. */
static bool w_settle(WReqs *out, WPendings *list) {
    for (bool more = true; more && list->count; ) {
        more = false;
        uint32_t left = 0;
        for (uint32_t i = 0; i < list->count; i++) {
            WReqs before = *out;
            if (w_settle_one(out, &list->items[i])) {
                more = true;
                continue;
            }
            out->count = before.count;
            list->items[left++] = list->items[i];
        }
        list->count = left;
    }
    return !list->count;
}

static void w_wait_bounds(WPendings *p, const Ty *subject, AstType *const *types, uint32_t count, const Dcl *scope) {
    for (uint32_t i = 0; i < count; i++)
        *ONE_PUSH(w_arena(), p) = (WPending){.subject = subject, .r = types[i], .scope = scope};
}

static void w_proto_facts(const Dcl *proto) {
    WDcl *w = w_of(proto);
    if (w->reqs_state) return;
    w->reqs_state = 1;
    WPendings list = {0};
    const Ty *self = ty_param(world.cx, 0, 0, false);
    w_add(&w->reqs, (GenReq){.kind = GEN_CONFORMS, .subject = self, .proto = proto});   /* only to find names */
    w_wait_bounds(&list, self, w->inherits, w->inherit_count, proto);
    for (uint32_t i = 0; i < w->members.count; i++) {
        const Dcl *m = w->members.items[i];
        if (m->kind != DCL_ASSOC) continue;
        const Ty *subject = ty_assoc_raw(world.cx, self, w_assoc_root(proto, m->name));
        w_wait_bounds(&list, subject, w_of(m)->inherits, w_of(m)->inherit_count, proto);
        w_wait_where(&list, w_of(m)->where, proto);
    }
    w_wait_where(&list, w->where, proto);
    bool done = w_settle(&w->reqs, &list);
    w->reqs.items++;
    w->reqs.count--;
    w->reqs.cap--;
    w->reqs_state = done ? 2 : 3;
}

/* ---- Signatures ---- */

static bool w_sig_facts(WDcl *w);

static void w_take_facts(WDcl *w, const Dcl *from) {
    WDcl *f = w_of(from);
    w_sig_facts(f);
    for (uint32_t i = 0; i < f->reqs.count; i++) w_add(&w->reqs, f->reqs.items[i]);
    for (uint32_t i = 0; i < f->params.count; i++) *ONE_PUSH(w_arena(), &w->params) = f->params.items[i];
    for (uint32_t i = 0; i < f->counts.count; i++) *ONE_PUSH(w_arena(), &w->counts) = f->counts.items[i];
}

static void w_own_params(WDcl *w, WPendings *list) {
    const Dcl *d = &w->d;
    uint32_t depth = w_depth(d), n = 0;
    for (uint32_t i = 0; w->generics && i < w->generics->param_count; i++, n++) {
        const AstGenericParam *g = &w->generics->params[i];
        StrView name;
        bool value = w_named(g->constraint, &name) && sv_eq_cstr(name, "Int");
        *ONE_PUSH(w_arena(), &w->params) = (GenParam){.is_pack = g->is_pack, .is_value = value};
        if (g->constraint && !value) w_wait_bounds(list, ty_param(world.cx, depth, n, g->is_pack), &g->constraint, 1, d);
    }
    for (uint32_t i = 0; i < w->somes.count; i++, n++) {
        AstType *bound = w->somes.items[i]->as.unary.inner;
        *ONE_PUSH(w_arena(), &w->params) = (GenParam){.is_pack = false};
        w_wait_bounds(list, ty_param(world.cx, depth, n, false), &bound, 1, d);
    }
    if (n) *ONE_PUSH(w_arena(), &w->counts) = n;
}

/* An extension takes the parameters of its type, copyable again unless it says otherwise. */
static void w_extension_facts(WDcl *w, WPendings *list) {
    const Dcl *n = w_nominal(&w->d);
    if (!n) return;
    if (n->kind == DCL_PROTOCOL) {
        *ONE_PUSH(w_arena(), &w->params) = (GenParam){.is_pack = false};
        *ONE_PUSH(w_arena(), &w->counts) = 1;
        w_proto_facts(n);
        w_add(&w->reqs, (GenReq){.kind = GEN_CONFORMS, .subject = ty_param(world.cx, 0, 0, false), .proto = n});
        return;
    }
    w_take_facts(w, n);
    uint32_t kept = 0;
    for (uint32_t i = 0; i < w->reqs.count; i++)
        if (w->reqs.items[i].kind != GEN_INVERSE) w->reqs.items[kept++] = w->reqs.items[i];
    w->reqs.count = kept;
    for (uint32_t i = 0; i < w->params.count; i++) w->params.items[i].not_copyable = w->params.items[i].not_escapable = false;
    const AstType *t = w->d.ast->as.type_decl.ext_type;
    const Ty *self = w_self_type(n);
    for (uint32_t i = 0; t->kind == TYPE_NAMED && i < t->as.named.generic_arg_count; i++) {
        const Ty *a = w_type(t->as.named.generic_args[i], w->d.parent, NULL);
        if (a && i < self->as.nominal.arg_count)
            w_add(&w->reqs, (GenReq){.kind = GEN_SAME_TYPE, .subject = self->as.nominal.args[i], .type = a});
    }
    (void)list;
}

static bool w_sig_facts(WDcl *w) {
    if (w->reqs_state) return w->reqs_state == 2;
    w->reqs_state = 1;
    WPendings list = {0};
    if (w->d.kind == DCL_EXTENSION) w_extension_facts(w, &list);
    else {
        if (w->d.parent && w->d.parent->kind == DCL_PROTOCOL) {
            *ONE_PUSH(w_arena(), &w->params) = (GenParam){.is_pack = false};
            *ONE_PUSH(w_arena(), &w->counts) = 1;
            w_proto_facts(w->d.parent);
            w_add(&w->reqs, (GenReq){.kind = GEN_CONFORMS, .subject = ty_param(world.cx, 0, 0, false), .proto = w->d.parent});
        } else if (w->d.parent && w->d.parent->kind != DCL_MODULE) {
            w_take_facts(w, w->d.parent);
        }
        w_own_params(w, &list);
    }
    w_wait_where(&list, w->where, &w->d);
    bool done = w_settle(&w->reqs, &list);
    if (w->d.kind == DCL_FUNC || w->d.kind == DCL_INIT || w->d.kind == DCL_SUBSCRIPT) {
        for (uint32_t i = 0; i < w->d.ast->as.func_decl.param_count; i++)
            w_infer(&w->reqs, w_type(w->d.ast->as.func_decl.params[i].type, &w->d, &w->reqs));
        w_infer(&w->reqs, w_type(w->d.ast->as.func_decl.ret_type, &w->d, &w->reqs));
    }
    w->reqs_state = done ? 2 : 3;
    return done;
}

/* ---- dcl.h ---- */

WEAK DclTable *dcl_table_new(Arena *arena) { (void)arena; return NULL; }
WEAK const Dcl *dcl_this_module(OneCx *cx) { (void)cx; return world.module; }
WEAK const Dcl *dcl_module(OneCx *cx, StrView name) {
    (void)cx;
    return !world.cx ? NULL : sv_eq_cstr(name, "Swift") ? world.swift : sv_eq(name, world.module->name) ? world.module : NULL;
}
WEAK const Dcl *dcl_find_type(OneCx *cx, const char *module, const char *path) {
    const Dcl *d = dcl_module(cx, sv_from_cstr(module));
    while (d && *path) {
        size_t n = strcspn(path, ".");
        const Dcl *next = w_type_member(d, sv_make(path, (uint32_t)n));
        d = next;
        path += n + (path[n] == '.');
    }
    return d;
}
WEAK const char *dcl_full_name(OneCx *cx, const Dcl *d) {
    OneText t = {.arena = cx->arena};
    if (d->parent) one_text(&t, "%s.", dcl_full_name(cx, d->parent->kind == DCL_EXTENSION ? w_nominal(d->parent) : d->parent));
    one_text_sv(&t, d->name);
    if (d->kind == DCL_FUNC) {
        one_text(&t, "(");
        for (uint32_t i = 0; i < d->ast->as.func_decl.param_count; i++) {
            StrView l = d->ast->as.func_decl.params[i].label;
            one_text_sv(&t, l.len ? l : d->ast->as.func_decl.params[i].name.name);
            one_text(&t, ":");
        }
        one_text(&t, ")");
    }
    return t.items;
}
WEAK const Dcl *dcl_find(OneCx *cx, const char *module, const char *type, const char *full_name, const char *type_text) {
    const Dcl *d = type && *type ? dcl_find_type(cx, module, type) : dcl_module(cx, sv_from_cstr(module));
    (void)type_text;
    for (uint32_t i = 0; d && i < w_of(d)->members.count; i++) {
        const char *full = dcl_full_name(cx, w_of(d)->members.items[i]);
        const char *own = strrchr(full, '.');
        if (own && !strcmp(own + 1, full_name)) return w_of(d)->members.items[i];
    }
    return NULL;
}
WEAK const Dcl *dcl_known(OneCx *cx, DclKnown which) {
    static const char *const names[][2] = {
#define X(id, module, name) [DCL_K_##id] = {module, name},
        DCL_KNOWN_TYPES(X)
#undef X
    };
    if (!world.cx || which >= sizeof names / sizeof names[0] || !names[which][0]) return NULL;
    if (!world.known_done[which]) {
        world.known[which] = dcl_find_type(cx, "Swift", names[which][1]);
        world.known_done[which] = 1;
    }
    return world.known[which];
}
WEAK const Dcl *dcl_nominal(OneCx *cx, const Dcl *d) { (void)cx; return w_nominal(d); }
WEAK const Dcl *dcl_module_of(const Dcl *d) {
    while (d->parent) d = d->parent;
    return d;
}
WEAK bool dcl_top_level(OneCx *cx, uint32_t file, DclList *out) {
    (void)cx;
    (void)file;
    *out = (DclList){w_of(world.module)->members.items, w_of(world.module)->members.count};
    return true;
}
WEAK bool dcl_members(OneCx *cx, const Dcl *type_or_ext, DclList *out) {
    (void)cx;
    *out = (DclList){w_of(type_or_ext)->members.items, w_of(type_or_ext)->members.count};
    return true;
}
WEAK bool dcl_proto_reqs(OneCx *cx, const Dcl *proto, const GenReq **out, uint32_t *count) {
    (void)cx;
    w_proto_facts(proto);
    *out = w_of(proto)->reqs.items;
    *count = w_of(proto)->reqs.count;
    return w_of(proto)->reqs_state == 2;
}
WEAK const GenSig *dcl_req_sig(OneCx *cx, const Dcl *proto) {
    return ty_req_sig(cx, proto);
}
/* Nobody here asks what `P<A>` names. */
WEAK bool dcl_primary(OneCx *cx, const Dcl *proto, DclList *out) {
    (void)cx;
    (void)proto;
    (void)out;
    return false;
}
WEAK bool dcl_sig(OneCx *cx, const Dcl *d, const GenSig **out) {
    WDcl *w = w_of(d);
    *out = NULL;
    if (d->kind == DCL_PROTOCOL) {
        uint32_t one = 1;
        GenParam p = {.is_pack = false};
        GenReq r = {.kind = GEN_CONFORMS, .subject = ty_param(cx, 0, 0, false), .proto = d};
        return (*out = ty_sig(cx, &one, 1, &p, &r, 1)) != NULL;
    }
    if (w->sig_state) {
        *out = w->sig;
        return w->sig_state == 2;
    }
    w->sig_state = 1;
    bool ok = w_sig_facts(w);
    if (ok && w->params.count)
        w->sig = ty_sig(cx, w->counts.items, w->counts.count, w->params.items, w->reqs.items, w->reqs.count);
    ok = ok && (!w->params.count || w->sig);
    w->sig_state = ok ? 2 : 3;
    *out = w->sig;
    return ok;
}
/* The parameters of `owner`, and one more for its `some` result. */
WEAK const GenSig *dcl_opaque_sig(OneCx *cx, const Dcl *owner) {
    const WDcl *w = w_of(owner);
    const AstType *ret = owner->kind == DCL_FUNC ? owner->ast->as.func_decl.ret_type : NULL;
    const GenSig *outer;
    if (!ret || ret->kind != TYPE_OPAQUE || !dcl_sig(cx, owner, &outer)) return NULL;
    uint32_t depth = outer ? outer->depth_count : 0, n = outer ? outer->param_count : 0;
    uint32_t *counts = ONE_NEW_N(cx->arena, uint32_t, depth + 1);
    GenParam *params = ONE_NEW_N(cx->arena, GenParam, n + 1);
    if (depth) memcpy(counts, outer->depth_counts, depth * sizeof *counts);
    if (n) memcpy(params, outer->params, n * sizeof *params);
    counts[depth] = 1;
    WReqs reqs = {0};
    for (uint32_t i = 0; outer && i < outer->req_count; i++) w_add(&reqs, outer->reqs[i]);
    if (!w_bound(&reqs, ty_param(cx, depth, 0, false), ret, owner, &w->reqs)) return NULL;
    return ty_sig(cx, counts, depth + 1, params, reqs.items, reqs.count);
}
WEAK bool dcl_superclass(OneCx *cx, const Dcl *cls, const Ty **out) {
    const WDcl *w = w_of(cls);
    (void)cx;
    *out = NULL;
    for (uint32_t i = 0; i < w->inherit_count; i++) {
        const Dcl *d = w_find(w->inherits[i], cls);
        if (d && d->kind == DCL_CLASS) return (*out = w_type(w->inherits[i], cls, NULL)) != NULL;
    }
    return true;
}
WEAK const Ty *dcl_type(OneCx *cx, const Dcl *d) {
    const Ty *t = d->kind == DCL_TYPEALIAS ? w_of_decl(d, NULL, NULL, d, &w_of(d->parent)->reqs)
                  : d->kind == DCL_VAR ? w_type(w_of(d)->written, d, &w_of(w_nominal(d))->reqs)
                  : dcl_is_type(d) ? w_self_type(d) : NULL;
    return t ? t : ty_unknown(cx);
}

WEAK bool dcl_params(OneCx *cx, const Dcl *d, const DclParam **out, uint32_t *count) {
    const AstEnumCaseElem *e = w_of(d)->the_case;
    if (!e) return false;
    DclParam *params = ONE_NEW_N(cx->arena, DclParam, e->assoc_count + 1);
    for (uint32_t i = 0; i < e->assoc_count; i++) {
        params[i].label = e->assoc_params[i].label.len ? e->assoc_params[i].label : e->assoc_params[i].name.name;
        params[i].type = w_type(e->assoc_params[i].type, d, &w_of(w_nominal(d))->reqs);
        if (!params[i].type) return false;
    }
    *out = params;
    *count = e->assoc_count;
    return true;
}

/* The protocols that a type or extension states, `Codable` taken apart. */
static void w_stated(const AstType *t, const Dcl *scope, WList *out) {
    if (t->kind == TYPE_COMPOSITION)
        for (uint32_t i = 0; i < t->as.comp.type_count; i++) w_stated(t->as.comp.types[i], scope, out);
    if (t->kind == TYPE_ATTRIBUTED) w_stated(t->as.attributed.inner, scope, out);
    const Dcl *d = w_find(t, scope);
    if (d && d->kind == DCL_TYPEALIAS) w_stated(d->ast->as.alias_decl.aliased_type, d, out);
    if (d && d->kind == DCL_PROTOCOL) *ONE_PUSH(w_arena(), out) = d;
}
static bool w_inherits(const Dcl *p, const Dcl *base) {
    WList bases = {0};
    if (p == base) return true;
    for (uint32_t i = 0; i < w_of(p)->inherit_count; i++) w_stated(w_of(p)->inherits[i], p, &bases);
    for (uint32_t i = 0; i < bases.count; i++)
        if (w_inherits(bases.items[i], base)) return true;
    return false;
}
/* `t` in the clause of the protocol `p`. */
static void w_family_of(const AstType *t, const Dcl *p, WList *all, bool *class_bound) {
    WList stated = {0};
    StrView name;
    if (t->kind == TYPE_COMPOSITION)
        for (uint32_t i = 0; i < t->as.comp.type_count; i++) w_family_of(t->as.comp.types[i], p, all, class_bound);
    const Dcl *d = t->kind == TYPE_NAMED ? w_find(t, p) : NULL;
    *class_bound |= (w_named(t, &name) && sv_eq_cstr(name, "AnyObject")) || (d && d->kind == DCL_CLASS);
    if (t->kind != TYPE_COMPOSITION) w_stated(t, p, &stated);
    for (uint32_t i = 0; i < stated.count; i++) {
        bool there = false;
        for (uint32_t k = 0; k < all->count; k++) there |= all->items[k] == stated.items[i];
        if (!there) *ONE_PUSH(w_arena(), all) = stated.items[i];
    }
}
WEAK bool dcl_proto_family(OneCx *cx, const Dcl *proto, DclList *out, bool *class_bound) {
    (void)cx;
    WList all = {0};
    *class_bound = false;
    *ONE_PUSH(w_arena(), &all) = proto;
    for (uint32_t i = 0; i < all.count; i++) {
        const Dcl *p = all.items[i];
        const AstWhereClause *c = w_of(p)->where;
        *class_bound |= (p->flags & DCL_F_OBJC) != 0;
        for (uint32_t k = 0; k < w_of(p)->inherit_count; k++) w_family_of(w_of(p)->inherits[k], p, &all, class_bound);
        for (uint32_t k = 0; c && k < c->req_count; k++)
            if (c->reqs[k].kind == REQ_CONFORM && c->reqs[k].lhs->kind == TYPE_SELF) w_family_of(c->reqs[k].rhs, p, &all, class_bound);
    }
    *out = (DclList){all.items, all.count};
    return true;
}
static const DclConf *w_conf(OneCx *cx, const Dcl *type, const Dcl *proto, const Dcl *where) {
    WList stated = {0};
    for (uint32_t i = 0; i < w_of(where)->inherit_count; i++) w_stated(w_of(where)->inherits[i], where, &stated);
    bool found = false;
    for (uint32_t i = 0; i < stated.count; i++) found |= w_inherits(stated.items[i], proto);
    const GenSig *sig, *own;
    if (!found || !dcl_sig(cx, where, &sig) || !dcl_sig(cx, type, &own)) return NULL;
    DclConf *c = ONE_NEW(w_arena(), DclConf);
    *c = (DclConf){.type = type, .proto = proto, .where = where, .sig = sig, .conditional = sig != own};
    *ONE_PUSH(w_arena(), &w_of(type)->confs) = c;
    return c;
}
WEAK bool dcl_find_conformance(OneCx *cx, const Dcl *type, const Dcl *proto, const DclConf **out) {
    WDcl *w = w_of(type);
    *out = NULL;
    for (uint32_t i = 0; i < w->confs.count; i++)
        if (w->confs.items[i]->proto == proto) {
            *out = w->confs.items[i];
            return true;
        }
    *out = w_conf(cx, type, proto, type);
    for (uint32_t i = 0; !*out && i < w->extensions.count; i++) *out = w_conf(cx, type, proto, w->extensions.items[i]);
    return true;
}
WEAK bool dcl_witness(OneCx *cx, const DclConf *conf, const Dcl *requirement, DclWitness *out) {
    memset(out, 0, sizeof *out);
    if (requirement->kind != DCL_ASSOC) return false;
    const Dcl *d = w_type_member(conf->type, requirement->name);
    if (!d) {
        const Ty *p = w_param(conf->type, requirement->name);
        if (!p) return false;
        WDcl *w = ONE_NEW(w_arena(), WDcl);
        w->d = (Dcl){.kind = DCL_TYPEALIAS, .name = requirement->name, .parent = conf->type, .flags = DCL_F_IMPLICIT};
        w->type = p;
        d = &w->d;
    }
    out->decl = d;
    out->sig = conf->sig;
    out->subs = conf->sig ? ty_substs_identity(cx, conf->sig) : NULL;
    return true;
}

/* ---- Opening ---- */

/* False: a source does not parse. The texts have to stay. */
static bool w_enter_source(const Dcl *module, const char *text) {
    ParseResult result;
    const SourceFile *f = parse_source_file(w_arena(), text, (uint32_t)strlen(text), &result);
    if (!result.ok) {
        fprintf(stderr, "%u:%u: %s\n", result.first_error.loc.line, result.first_error.loc.col, result.first_error.msg);
        return false;
    }
    for (uint32_t i = 0; i < f->decl_count; i++) w_enter(f->decls[i], module);
    return true;
}

static bool world_open(OneCx *cx, const char *library, const char *source) {
    memset(&world, 0, sizeof world);
    world.cx = cx;
    SrcLoc none = one_no_loc();
    world.swift = &w_new(DCL_MODULE, sv_from_cstr("Swift"), NULL, NULL, none)->d;
    world.module = &w_new(DCL_MODULE, sv_from_cstr("M"), NULL, NULL, none)->d;
    if (!w_enter_source(world.swift, library) || !w_enter_source(world.module, source)) return false;
    for (uint32_t i = 0; i < world.all.count; i++) {
        const Dcl *d = world.all.items[i], *n = d->kind == DCL_EXTENSION ? w_nominal(d) : NULL;
        if (n) *ONE_PUSH(w_arena(), &w_of(n)->extensions) = d;
    }
    return true;
}

#endif /* RAPIDC_P02_WORLD_H */
