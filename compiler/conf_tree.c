/*
 * conf_tree.c - protocols and the conformances of plain structs straight from the syntax tree, for the path in sema.c.
 *
 * Without library evolution the descriptor says of each member only what kind of entry it has, so the types of the
 * members are not needed. Inherited protocols must be declared in the same module; those of other modules, requirements on
 * associated types and members that may repeat an inherited one are refused. The general path describes protocols from
 * dcl.h; this file goes with the path that calls it.
 */
#include "conf.h"

#include "ast.h"

#include <stdio.h>
#include <string.h>

typedef struct {
    RtEmit *e;
    RtDecl *proto;
    ConfRequirement *list;
    size_t n, cap;
    ConfAssociated *assocs;         /* one more than declared, at most the number of members */
} Members;

static bool add(Members *m, RtMethodKind kind, RtDeclKind decl_kind, StrView name, bool is_static, bool async) {
    Arena *a = m->e->arena;
    if (m->n == m->cap) {
        size_t cap = m->cap ? m->cap * 2 : 16;
        ConfRequirement *list = ARENA_ALLOC_N(a, ConfRequirement, cap);
        if (!list) return rt_refuse(m->e, "out of memory");
        if (m->n) memcpy(list, m->list, m->n * sizeof(*list));
        m->list = list;
        m->cap = cap;
    }
    RtDecl *d = ARENA_ALLOC(a, RtDecl);
    RtType *t = ARENA_ALLOC(a, RtType);
    if (!d || !t) return rt_refuse(m->e, "out of memory");
    t->kind = RT_TY_FUNC;
    t->async = async;
    d->kind = decl_kind;
    d->name = arena_copy_sv(a, name).ptr;
    d->parent = m->proto;
    d->is_static = is_static;
    if (decl_kind == RT_DECL_FUNC) d->type = t;
    m->list[m->n++] = (ConfRequirement){ .kind = kind, .member = d, .async = async };
    return true;
}

static bool add_accessors(Members *m, RtDeclKind kind, StrView name, bool is_static, const AstAccessor *list, uint32_t count) {
    bool get = false, set = false, async = false;
    for (uint32_t i = 0; i < count; i++) {
        bool *seen = sv_eq_cstr(list[i].kind, "get") ? &get : sv_eq_cstr(list[i].kind, "set") ? &set : NULL;
        if (!seen || *seen) return rt_refuse(m->e, "protocol with an accessor other than get and set");
        async = async || list[i].is_async || (list[i].mods & MOD_ASYNC);
        *seen = true;
    }
    if (!get) return rt_refuse(m->e, "protocol with a property that has no getter");
    if (!add(m, RT_M_GETTER, kind, name, is_static, async)) return false;
    return !set || (add(m, RT_M_SETTER, kind, name, is_static, false) && add(m, RT_M_MODIFY, kind, name, is_static, false));
}

/* An attribute with a leading underscore or `objc` can change the record. */
static bool plain_attributes(const AstAttrList *list) {
    for (uint32_t i = 0; i < list->count; i++) {
        StrView n = list->items[i].name;
        if (!n.len || n.ptr[0] == '_' || (n.len >= 4 && !memcmp(n.ptr, "objc", 4))) return false;
    }
    return true;
}

static bool add_member(Members *m, const AstDecl *d) {
    bool is_static = (d->mods & (MOD_STATIC | MOD_CLASS)) != 0;
    if (!plain_attributes(&d->attrs) || (d->mods & (MOD_OPTIONAL | MOD_DISTRIBUTED | MOD_OVERRIDE)))
        return rt_refuse(m->e, "protocol with a member of a special kind");
    switch (d->kind) {
    case DECL_FUNC:
        return add(m, RT_M_METHOD, RT_DECL_FUNC, d->as.func_decl.name.name, is_static, (d->mods & MOD_ASYNC) != 0);
    case DECL_INIT: {
        static const char kInit[] = "init";
        return add(m, RT_M_INIT, RT_DECL_FUNC, (StrView){ kInit, 4 }, false, (d->mods & MOD_ASYNC) != 0);
    }
    case DECL_VAR:
        for (uint32_t i = 0; i < d->as.var_decl.binding_count; i++) {
            const AstPatternBinding *b = &d->as.var_decl.bindings[i];
            if (!b->pattern || b->pattern->kind != PAT_IDENT) return rt_refuse(m->e, "protocol with a property pattern");
            if (!add_accessors(m, RT_DECL_VAR, b->pattern->as.ident.name, is_static, b->accessors, b->accessor_count))
                return false;
        }
        return true;
    case DECL_SUBSCRIPT: {
        static const char kSubscript[] = "subscript";
        return add_accessors(m, RT_DECL_SUBSCRIPT, (StrView){ kSubscript, 9 }, is_static, d->as.func_decl.accessors,
                             d->as.func_decl.accessor_count);
    }
    case DECL_ASSOCIATEDTYPE: {
        if (d->as.alias_decl.inherit_count || d->as.alias_decl.where_clause.req_count || d->as.alias_decl.aliased_type)
            return rt_refuse(m->e, "protocol with a requirement or a default for an associated type");
        const char *name = arena_copy_sv(m->e->arena, d->as.alias_decl.name.name).ptr;
        ((const char **)(uintptr_t)m->proto->assoc_names)[m->proto->nassoc] = name;
        m->assocs[m->proto->nassoc++] = (ConfAssociated){ .name = name };
        return true;
    }
    default:
        return rt_refuse(m->e, "protocol with a declaration that has a record of its own");
    }
}

static RtAccess access_of(const AstDecl *d) {
    return d->mods & MOD_PUBLIC ? RT_ACCESS_PUBLIC : d->mods & MOD_PACKAGE ? RT_ACCESS_PACKAGE
         : d->mods & MOD_FILEPRIVATE ? RT_ACCESS_FILEPRIVATE : d->mods & MOD_PRIVATE ? RT_ACCESS_PRIVATE : RT_ACCESS_INTERNAL;
}

/* A protocol and what it is described with. */
typedef struct Tree {
    RtDecl decl;
    Members members;
    ConfProtocol proto;
    const struct Tree **bases;      /* as written */
} Tree;

static bool repeats(const Tree *t, const RtDecl *member) {
    for (size_t i = 0; i < t->members.n; i++) {
        const RtDecl *d = t->members.list[i].member;
        if (d->kind == member->kind && !strcmp(d->name, member->name)) return true;
    }
    for (size_t i = 0; i < t->decl.ninherited; i++)
        if (repeats(t->bases[i], member)) return true;
    return false;
}

/* Each use of a protocol is described anew, so names tell which are the same; all are of this module. */
static bool inherits(const Tree *t, const char *name) {
    for (size_t i = 0; i < t->decl.ninherited; i++)
        if (!strcmp(t->bases[i]->decl.name, name) || inherits(t->bases[i], name)) return true;
    return false;
}

/* Base i is written before, or another base inherits it: Swift gives it no requirement. */
static bool implied(const Tree *t, size_t i) {
    const char *name = t->decl.inherited[i]->name;
    for (size_t k = 0; k < t->decl.ninherited; k++)
        if ((k < i && !strcmp(t->decl.inherited[k]->name, name)) || (k != i && inherits(t->bases[k], name))) return true;
    return false;
}

static const Tree *describe(RtEmit *e, const RtDecl *module, const AstDecl *d, ConfFind find, void *ctx, unsigned depth);

/* AnyObject and Sendable are part of the language and have no table. Everything else needs a record. */
static bool add_inherited(RtEmit *e, Tree *t, const RtDecl *module, const AstType *type, ConfFind find, void *ctx,
                          unsigned depth) {
    const AstDecl *base = NULL;
    bool same_file = false;
    if (!type || type->kind != TYPE_NAMED || type->as.named.base || type->as.named.generic_arg_count ||
        !find(ctx, type->as.named.name.name, &base, &same_file))
        return rt_refuse(e, "protocol that inherits from something not known here");
    if (!base) {
        if (sv_eq_cstr(type->as.named.name.name, "Sendable")) return true;
        if (sv_eq_cstr(type->as.named.name.name, "AnyObject")) return t->decl.class_bound = true;
        return rt_refuse(e, "protocol that inherits from one of another module");
    }
    if (base->kind != DECL_PROTOCOL || depth >= 64) return rt_refuse(e, "protocol that inherits from something else");
    const Tree *b = describe(e, module, base, find, ctx, depth + 1);
    if (!b) return false;
    ((Tree *)(uintptr_t)b)->decl.origin = same_file ? RT_ORIGIN_FILE : RT_ORIGIN_MODULE;
    if (b->decl.class_bound) t->decl.class_bound = true;
    t->bases[t->decl.ninherited] = b;
    ((const RtDecl **)(uintptr_t)t->decl.inherited)[t->decl.ninherited++] = &b->decl;
    return true;
}

static const Tree *describe(RtEmit *e, const RtDecl *module, const AstDecl *d, ConfFind find, void *ctx, unsigned depth) {
    static const unsigned kOne = 1;
    uint32_t nbases = d->as.type_decl.inherit_count, nmembers = d->as.type_decl.member_count;
    Tree *t = ARENA_ALLOC(e->arena, Tree);
    RtType *self = ARENA_ALLOC(e->arena, RtType);
    RtRequirement *reqs = ARENA_ALLOC_N(e->arena, RtRequirement, nbases + 1u);
    if (!t || !self || !reqs) { rt_refuse(e, "out of memory"); return NULL; }
    self->kind = RT_TY_PARAM;
    t->decl = (RtDecl){ .kind = RT_DECL_PROTOCOL, .parent = module, .access = access_of(d),
                        .name = arena_copy_sv(e->arena, d->as.type_decl.name.name).ptr,
                        .inherited = ARENA_ALLOC_N(e->arena, const RtDecl *, nbases + 1u),
                        .assoc_names = ARENA_ALLOC_N(e->arena, const char *, nmembers + 1u) };
    t->bases = ARENA_ALLOC_N(e->arena, const Tree *, nbases + 1u);
    t->members = (Members){ .e = e, .proto = &t->decl, .assocs = ARENA_ALLOC_N(e->arena, ConfAssociated, nmembers + 1u) };
    if (!t->bases || !t->decl.inherited || !t->decl.assoc_names || !t->members.assocs) {
        rt_refuse(e, "out of memory");
        return NULL;
    }
    if (!plain_attributes(&d->attrs)) { rt_refuse(e, "protocol with a special attribute"); return NULL; }
    if (d->as.type_decl.where_clause.req_count) { rt_refuse(e, "protocol with requirements on types"); return NULL; }
    bool object = false;
    for (uint32_t i = 0; i < nbases; i++) {
        size_t before = t->decl.ninherited;
        bool was = t->decl.class_bound;
        if (!add_inherited(e, t, module, d->as.type_decl.inherits[i], find, ctx, depth)) return NULL;
        object = object || (t->decl.class_bound && !was && t->decl.ninherited == before);
    }
    for (uint32_t i = 0; i < nmembers; i++)
        if (!add_member(&t->members, d->as.type_decl.members[i])) return NULL;
    for (size_t i = 0; i < t->members.n; i++)
        for (size_t k = 0; k < t->decl.ninherited; k++)
            if (repeats(t->bases[k], t->members.list[i].member)) {
                rt_refuse(e, "protocol with a member that may repeat an inherited one");
                return NULL;
            }

    RtGenericSig sig = { .params_per_depth = &kOne, .ndepths = 1, .reqs = reqs };
    if (object) reqs[sig.nreqs++] = (RtRequirement){ .kind = RT_REQ_ANY_OBJECT, .subject = self };
    for (size_t i = 0; i < t->decl.ninherited; i++) {
        if (implied(t, i)) continue;
        reqs[sig.nreqs++] = (RtRequirement){ .kind = RT_REQ_CONFORMS, .subject = self, .proto = t->decl.inherited[i] };
    }
    if (!rt_sig_canonicalize(e, &sig)) return NULL;
    t->proto = (ConfProtocol){ .decl = &t->decl, .reqs = sig.reqs, .nreqs = sig.nreqs, .assocs = t->members.assocs,
                               .nassocs = t->decl.nassoc, .members = t->members.list, .nmembers = t->members.n };
    return t;
}

/* Hands out the symbol or the reason, and frees the memory. */
static bool finish(RtEmit *e, bool ok, const char *symbol, char *out, size_t cap, char *reason, size_t reason_cap) {
    if (ok && (!symbol || strlen(symbol) >= cap)) ok = rt_refuse(e, "a name is too long here");
    if (ok) memcpy(out, symbol, strlen(symbol) + 1);
    else if (reason_cap) snprintf(reason, reason_cap, "%s", e->error ? e->error : "not possible");
    arena_free(e->arena);
    return ok;
}

bool conf_emit_tree_protocol(CgModule *mod, const AstDecl *d, const char *module_name, ConfFind find, void *ctx,
                             char *symbol, size_t symbol_cap, size_t *entries, char *reason, size_t reason_cap) {
    Arena arena;
    arena_init(&arena, 4096);
    RtDecl module = { .kind = RT_DECL_MODULE, .name = module_name };
    RtEmit e = { .mod = mod, .arena = &arena, .module = &module };
    const Tree *t = describe(&e, &module, d, find, ctx, 0);
    bool ok = t && conf_entries(&e, &t->proto, entries) && conf_emit_protocol(&e, &t->proto);
    return finish(&e, ok, ok ? rt_symbol(&e, &t->decl, RT_SYM_DESCRIPTOR) : NULL, symbol, symbol_cap, reason, reason_cap);
}

bool conf_emit_tree_conformance(CgModule *mod, const AstDecl *type, const AstDecl *stated, const AstDecl *proto,
                                const char *module_name, ConfFind find, void *ctx, const char *const *symbols,
                                size_t nsymbols, char *table, size_t table_cap, char *reason, size_t reason_cap) {
    Arena arena;
    arena_init(&arena, 4096);
    RtDecl module = { .kind = RT_DECL_MODULE, .name = module_name };
    RtEmit e = { .mod = mod, .arena = &arena, .module = &module };
    RtDecl decl = { .kind = RT_DECL_STRUCT, .parent = &module, .access = access_of(type),
                    .name = arena_copy_sv(&arena, type->as.type_decl.name.name).ptr };
    RtType self = { .kind = RT_TY_NOMINAL, .decl = &decl };
    const Tree *t = describe(&e, &module, proto, find, ctx, 0);
    bool ok = t != NULL;
    /* An attribute can be a global actor, and then the conformance may be isolated. */
    if (ok && (type->attrs.count || stated->attrs.count || proto->attrs.count))
        ok = rt_refuse(&e, "conformance with attributes");
    if (ok && (type->kind != DECL_STRUCT || type->as.type_decl.generics.param_count ||
               stated->as.type_decl.where_clause.req_count || t->decl.class_bound))
        ok = rt_refuse(&e, "conformance of another type than a plain struct");
    if (ok && (t->proto.nreqs || t->proto.nassocs))
        ok = rt_refuse(&e, "conformance to a protocol that inherits or has associated types");
    for (uint32_t i = 0; ok && i < stated->as.type_decl.inherit_count; i++)
        if (stated->as.type_decl.inherits[i]->kind != TYPE_NAMED) ok = rt_refuse(&e, "conformance with attributes");
    if (ok && nsymbols != t->members.n) ok = rt_refuse(&e, "conformance with another number of members");
    ConfConformance c = { .type = &self, .proto = ok ? &t->proto : NULL, .context = &module, .symbols = symbols };
    ok = ok && conf_emit_conformance(&e, &c);
    return finish(&e, ok, ok ? conf_static_table(&e, &c) : NULL, table, table_cap, reason, reason_cap);
}
