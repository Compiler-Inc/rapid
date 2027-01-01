/*
 * rt_source.c — descriptions (rt_type.h) of the types that parsed files declare. See rt_source.h.
 *
 * It knows declarations, not expressions: a stored property without a type is refused unless its value is a literal.
 * Property wrappers, macros and conditional compilation have to be expanded in the tree before.
 */
#include "rt_source.h"

#include "parser.h"

#include <stdio.h>
#include <stdlib.h>

typedef struct {
    RtDecl *decl;
    const AstDecl *ast;             /* the type, or for an alias its declaration */
    const char *name;               /* qualified */
    const StrView *params;          /* names of the generic parameters it declares */
    unsigned nparams, depth;        /* depth: of these parameters */
    const char *discriminator;
    bool resolved_params;
    uint32_t next;                  /* hash chain, index + 1 */
    const AstDecl **exts;           /* the extensions that add conformances */
    size_t nexts, exts_cap;
} Entry;

struct RtSource {
    RtEmit *e;
    Entry *entries;                 /* types and aliases */
    size_t n, cap;
    uint32_t *buckets;
    size_t nbuckets;
    size_t *types;                  /* entries that are types */
    size_t ntypes, types_cap;
    struct { const AstDecl *ast; RtOrigin origin; const char *discriminator; } *exts;
    size_t nexts, exts_cap;
    unsigned alias_depth;
};

static char *text(RtSource *s, StrView v) { return arena_copy_bytes(s->e->arena, v.ptr, v.len); }

/* Growing arrays live in the arena too: the old copy is left behind, which costs at most as much again. */
static void *grown(RtSource *s, void *old, size_t n, size_t *cap, size_t size) {
    if (n < *cap) return old;
    size_t want = *cap ? *cap * 2u : 32u;
    void *p = arena_alloc_zero(s->e->arena, want * size, 16);
    if (n) memcpy(p, old, n * size);
    *cap = want;
    return p;
}

static size_t bucket_of(const RtSource *s, const char *name) { return sv_hash(sv_from_cstr(name)) & (s->nbuckets - 1u); }

static Entry *find(const RtSource *s, const char *name) {
    if (!s->nbuckets) return NULL;
    for (uint32_t i = s->buckets[bucket_of(s, name)]; i; i = s->entries[i - 1u].next)
        if (strcmp(s->entries[i - 1u].name, name) == 0) return &s->entries[i - 1u];
    return NULL;
}

static Entry *add_entry(RtSource *s, const char *name) {
    s->entries = grown(s, s->entries, s->n, &s->cap, sizeof(Entry));
    if (s->n >= s->nbuckets) {
        s->nbuckets = s->nbuckets ? s->nbuckets * 2u : 64u;
        s->buckets = ARENA_ALLOC_N(s->e->arena, uint32_t, s->nbuckets);
        for (size_t i = 0; i < s->n; i++) {
            size_t b = bucket_of(s, s->entries[i].name);
            s->entries[i].next = s->buckets[b];
            s->buckets[b] = (uint32_t)i + 1u;
        }
    }
    Entry *en = &s->entries[s->n++];
    size_t b = bucket_of(s, name);
    en->name = name;
    en->next = s->buckets[b];
    s->buckets[b] = (uint32_t)s->n;
    return en;
}

static const char *join(RtSource *s, const char *outer, const char *name) {
    if (!outer || !*outer) return name;
    size_t n = strlen(outer) + strlen(name) + 2u;
    char *p = (char *)arena_alloc(s->e->arena, n, 1);
    snprintf(p, n, "%s.%s", outer, name);
    return p;
}

RtSource *rt_source_new(RtEmit *e) {
    RtSource *s = ARENA_ALLOC(e->arena, RtSource);
    s->e = e;
    return s;
}

/* ---- Collecting declarations ---- */

static bool is_type_decl(const AstDecl *d) {
    return d->kind == DECL_STRUCT || d->kind == DECL_CLASS || d->kind == DECL_ACTOR || d->kind == DECL_ENUM ||
           d->kind == DECL_PROTOCOL;
}

static RtAccess access_of(uint64_t mods, RtAccess fallback) {
    if (mods & MOD_OPEN) return RT_ACCESS_OPEN;
    if (mods & MOD_PUBLIC) return RT_ACCESS_PUBLIC;
    if (mods & MOD_PACKAGE) return RT_ACCESS_PACKAGE;
    if (mods & MOD_INTERNAL) return RT_ACCESS_INTERNAL;
    if (mods & MOD_FILEPRIVATE) return RT_ACCESS_FILEPRIVATE;
    if (mods & MOD_PRIVATE) return RT_ACCESS_PRIVATE;
    return fallback;
}

/* The parser keeps the '@' of an attribute. */
static StrView attribute_name(const AstAttr *a) {
    return a->name.len && a->name.ptr[0] == '@' ? sv_make(a->name.ptr + 1, a->name.len - 1u) : a->name;
}

/* Attributes that change neither the stored properties nor the metadata. */
static bool harmless_attribute(StrView name) {
    static const char *const kNames[] = { "MainActor", "available", "frozen", "objc", "nonobjc", "objcMembers", "main",
        "unchecked", "discardableResult", "inlinable", "usableFromInline", "dynamicMemberLookup", "dynamicCallable",
        "propertyWrapper", "resultBuilder", "preconcurrency", "globalActor", "ViewBuilder", "warn_unqualified_access" };
    for (size_t i = 0; i < sizeof(kNames) / sizeof(kNames[0]); i++)
        if (sv_eq_cstr(name, kNames[i])) return true;
    return false;
}

static bool has_attribute(const AstAttrList *a, const char *name) {
    for (uint32_t i = 0; i < a->count; i++)
        if (sv_eq_cstr(attribute_name(&a->items[i]), name)) return true;
    return false;
}

static bool check_attributes(RtSource *s, const AstAttrList *a, const char *owner) {
    for (uint32_t i = 0; i < a->count; i++) {
        StrView name = attribute_name(&a->items[i]);
        if (!harmless_attribute(name)) return rt_refuse(s->e, "attribute @%.*s on '%s'", (int)name.len, name.ptr, owner);
    }
    return true;
}

static const RtDecl *outward(const RtDecl *d) { return d->kind == RT_DECL_EXTENSION ? d->extended : d->parent; }

/* Names inside a private type are private to the file as it is, so they need no discriminator. */
static bool in_private(const RtDecl *d) {
    for (; d && d->kind != RT_DECL_MODULE; d = outward(d))
        if (d->kind != RT_DECL_EXTENSION && d->access <= RT_ACCESS_FILEPRIVATE) return true;
    return false;
}

static bool collect(RtSource *s, const AstDecl *d, const RtDecl *parent, const char *outer, RtOrigin origin,
                    const char *discriminator, RtAccess fallback) {
    if (d->kind == DECL_IF_CONFIG) return rt_refuse(s->e, "#if around declarations");
    if (d->kind == DECL_TYPEALIAS) {
        Entry *en = add_entry(s, join(s, outer, text(s, d->as.alias_decl.name.name)));
        RtDecl *scope = ARENA_ALLOC(s->e->arena, RtDecl);   /* only a place to look names up from */
        scope->kind = RT_DECL_EXTENSION;
        scope->parent = parent;
        scope->extended = parent->kind == RT_DECL_MODULE ? NULL : parent;
        en->decl = scope;
        en->ast = d;
        return true;
    }
    if (!is_type_decl(d)) return true;
    const char *name = join(s, outer, text(s, d->as.type_decl.name.name));
    if (find(s, name)) return rt_refuse(s->e, "'%s' is declared twice", name);
    if (!check_attributes(s, &d->attrs, name)) return false;
    if (d->kind == DECL_ENUM && has_attribute(&d->attrs, "objc"))
        return rt_refuse(s->e, "@objc enum '%s', which is stored as its raw value", name);
    RtDecl *r = ARENA_ALLOC(s->e->arena, RtDecl);
    r->kind = d->kind == DECL_STRUCT ? RT_DECL_STRUCT : d->kind == DECL_ENUM ? RT_DECL_ENUM
            : d->kind == DECL_PROTOCOL ? RT_DECL_PROTOCOL : RT_DECL_CLASS;
    r->origin = origin;
    r->access = access_of(d->mods, fallback);
    r->name = text(s, d->as.type_decl.name.name);
    r->parent = parent;
    r->is_actor = r->is_default_actor = d->kind == DECL_ACTOR;
    r->is_final = d->kind == DECL_ACTOR || (d->mods & MOD_FINAL);
    for (uint32_t i = 0; i < d->as.type_decl.member_count; i++) r->has_deinit |= d->as.type_decl.members[i]->kind == DECL_DEINIT;
    r->usable_from_inline = has_attribute(&d->attrs, "usableFromInline");
    if (r->access <= RT_ACCESS_FILEPRIVATE && !in_private(parent)) {
        if (!discriminator) return rt_refuse(s->e, "private type '%s' without a file discriminator", name);
        r->discriminator = discriminator;
    }
    Entry *en = add_entry(s, name);
    en->decl = r;
    en->ast = d;
    en->discriminator = in_private(r) ? NULL : discriminator;
    s->types = grown(s, s->types, s->ntypes, &s->types_cap, sizeof(size_t));
    s->types[s->ntypes++] = s->n - 1u;
    /* members of a private type are fileprivate, and do not get the discriminator in their names */
    RtAccess inner = r->access < RT_ACCESS_INTERNAL ? r->access : RT_ACCESS_INTERNAL;
    for (uint32_t i = 0; i < d->as.type_decl.member_count; i++)
        if (!collect(s, d->as.type_decl.members[i], r, name, origin, discriminator,
                     inner < RT_ACCESS_INTERNAL ? RT_ACCESS_INTERNAL : inner)) return false;
    return true;
}

bool rt_source_add(RtSource *s, const SourceFile *file, RtOrigin origin, const char *discriminator) {
    for (uint32_t i = 0; i < file->decl_count; i++) {
        const AstDecl *d = file->decls[i];
        if (d->kind == DECL_EXTENSION) {
            s->exts = grown(s, s->exts, s->nexts, &s->exts_cap, sizeof(*s->exts));
            s->exts[s->nexts].ast = d;
            s->exts[s->nexts].origin = origin;
            s->exts[s->nexts++].discriminator = discriminator;
        } else if (!collect(s, d, s->e->module, "", origin, discriminator, RT_ACCESS_INTERNAL)) {
            return false;
        }
    }
    return true;
}

/* ---- Types ---- */

static bool resolve_params(RtSource *s, Entry *en);
static const RtType *resolve(RtSource *s, const AstType *t, const RtDecl *context, bool param_position);

static Entry *entry_of(const RtSource *s, const RtDecl *d) {
    /* through the name: a declaration does not know its entry */
    if (!d || d->kind == RT_DECL_MODULE) return NULL;
    size_t cap = 1;
    for (const RtDecl *p = d; p && p->kind != RT_DECL_MODULE; p = p->kind == RT_DECL_EXTENSION ? p->extended : p->parent)
        if (p->kind != RT_DECL_EXTENSION) cap += strlen(p->name) + 1u;
    char small[256], *buf = cap <= sizeof(small) ? small : (char *)arena_alloc(s->e->arena, cap, 1);
    size_t at = cap - 1u;
    buf[at] = '\0';
    for (const RtDecl *p = d; p && p->kind != RT_DECL_MODULE; p = p->kind == RT_DECL_EXTENSION ? p->extended : p->parent) {
        if (p->kind == RT_DECL_EXTENSION) continue;
        size_t n = strlen(p->name) + (buf[at] ? 1u : 0u);
        bool dot = buf[at] != '\0';
        at -= n;
        memcpy(buf + at, p->name, strlen(p->name));
        if (dot) buf[at + n - 1u] = '.';
    }
    Entry *en = find(s, buf + at);
    return en && en->decl == d ? en : NULL;
}

static const RtDecl *nominal_context(const RtDecl *d) {
    while (d && d->kind == RT_DECL_EXTENSION) d = d->extended;
    return d;
}

static const RtType *find_param(RtSource *s, StrView name, const RtDecl *context) {
    for (const RtDecl *d = context; d && d->kind != RT_DECL_MODULE; d = outward(d)) {
        Entry *en = d->kind == RT_DECL_EXTENSION ? NULL : entry_of(s, d);
        for (unsigned i = 0; en && i < en->nparams; i++)
            if (sv_eq(en->params[i], name)) return rt_type_param(s->e, en->depth, i);
    }
    return NULL;
}

/* The protocol among p and what it inherits that declares the associated type. */
static const RtDecl *declares_assoc(const RtDecl *p, const char *name) {
    for (size_t i = 0; i < p->nassoc; i++)
        if (strcmp(p->assoc_names[i], name) == 0) return p;
    for (size_t i = 0; i < p->ninherited; i++) {
        const RtDecl *q = p->inherited[i] ? declares_assoc(p->inherited[i], name) : NULL;
        if (q) return q;
    }
    return NULL;
}

static const RtType *assoc_member(RtSource *s, const RtType *base, const char *name, const RtDecl *context) {
    const RtDecl *d = nominal_context(context), *proto = NULL;
    if (d && d->kind == RT_DECL_PROTOCOL && base->kind == RT_TY_PARAM && base->depth == 0) proto = declares_assoc(d, name);
    for (size_t i = 0; d && !proto && i < d->sig.nreqs; i++)
        if (d->sig.reqs[i].kind == RT_REQ_CONFORMS && rt_type_equal(d->sig.reqs[i].subject, base))
            proto = declares_assoc(d->sig.reqs[i].proto, name);
    /* T.A.B: what the protocol of A demands */
    for (size_t i = 0; base->kind == RT_TY_ASSOC && !proto && i < base->proto->sig.nreqs; i++) {
        const RtRequirement *r = &base->proto->sig.reqs[i];
        if (r->kind == RT_REQ_CONFORMS && r->subject->kind == RT_TY_ASSOC && r->subject->result->kind == RT_TY_PARAM &&
            strcmp(r->subject->name, base->name) == 0) proto = declares_assoc(r->proto, name);
    }
    if (!proto) {
        rt_refuse(s->e, "unknown member type '%s' of a generic parameter", name);
        return NULL;
    }
    RtType *t = ARENA_ALLOC(s->e->arena, RtType);
    t->kind = RT_TY_ASSOC;
    t->result = base;
    t->proto = proto;
    t->name = name;
    return t;
}

static const RtType *existential(RtSource *s, const RtDecl *p) {
    RtType *t = ARENA_ALLOC(s->e->arena, RtType);
    t->kind = RT_TY_EXISTENTIAL;
    if (p) {
        const RtDecl **list = ARENA_ALLOC(s->e->arena, const RtDecl *);
        *list = p;
        t->protos = list;
        t->nprotos = 1;
    }
    return t;
}

/* Apply a declaration to written arguments, or inside itself to its own parameters. `outer`: arguments that a written
 * parent type gives, or NULL. */
static const RtType *apply(RtSource *s, const RtDecl *d, const AstType *t, const RtType *outer, const RtDecl *context) {
    size_t total = rt_sig_param_count(&d->sig), own = 0;
    Entry *en = entry_of(s, d);
    if (en) {
        if (!resolve_params(s, en)) return NULL;
        total = rt_sig_param_count(&d->sig);
        own = en->nparams;
    } else {
        own = total;
    }
    uint32_t given = t->kind == TYPE_NAMED ? t->as.named.generic_arg_count : 0;
    const RtType **args = ARENA_ALLOC_N(s->e->arena, const RtType *, total ? total : 1u);
    size_t inherited = total - own;
    const RtType *self = NULL;
    for (const RtDecl *c = nominal_context(context); c && c->kind != RT_DECL_MODULE; c = nominal_context(c->parent)) {
        const RtDecl *up = d;
        while (up && up != c && up->kind != RT_DECL_MODULE) up = nominal_context(up->parent);
        if (up == c) { self = rt_type_of_decl(s->e, c); break; }
    }
    for (size_t i = 0; i < inherited; i++) {
        const RtType *from = outer ? outer : self;
        if (!from || i >= from->nargs) {
            rt_refuse(s->e, "'%s' without the generic arguments of its parent", d->name);
            return NULL;
        }
        args[i] = from->args[i];
    }
    if (given == own) {
        for (uint32_t i = 0; i < given; i++)
            if (!(args[inherited + i] = resolve(s, t->as.named.generic_args[i], context, false))) return NULL;
    } else if (given == 0 && self && self->nargs >= total) {
        for (size_t i = inherited; i < total; i++) args[i] = self->args[i];
    } else {
        rt_refuse(s->e, "'%s' with %u generic arguments, it takes %zu", d->name, given, own);
        return NULL;
    }
    return rt_type_apply(s->e, d, args, total);
}

static const RtType *resolve_alias(RtSource *s, Entry *en, const AstType *t) {
    if (en->ast->as.alias_decl.generics.param_count || (t->kind == TYPE_NAMED && t->as.named.generic_arg_count)) {
        rt_refuse(s->e, "generic type alias '%s'", en->name);
        return NULL;
    }
    if (s->alias_depth > 64) {
        rt_refuse(s->e, "type alias '%s' refers to itself", en->name);
        return NULL;
    }
    s->alias_depth++;
    const RtType *r = resolve(s, en->ast->as.alias_decl.aliased_type, en->decl, false);
    s->alias_depth--;
    return r;
}

static const RtType *use_entry(RtSource *s, Entry *en, const AstType *t, const RtType *outer, const RtDecl *context) {
    if (en->ast->kind == DECL_TYPEALIAS) {
        const RtType *r = resolve_alias(s, en, t);
        return r && outer ? rt_type_substitute(s->e, r, &outer->decl->sig, outer->args) : r;
    }
    if (en->decl->kind == RT_DECL_PROTOCOL) return existential(s, en->decl);
    return apply(s, en->decl, t, outer, context);
}

static const RtType *resolve_named(RtSource *s, const AstType *t, const RtDecl *context) {
    const char *name = text(s, t->as.named.name.name);
    if (t->as.named.base) {
        const AstType *b = t->as.named.base;
        /* Swift.Int, Module.Type */
        if (b->kind == TYPE_NAMED && !b->as.named.base && !b->as.named.generic_arg_count) {
            const RtDecl *std = rt_std_decl(s->e, name);
            if (std && sv_eq_cstr(b->as.named.name.name, std->parent->name) && !find(s, std->parent->name))
                return std->kind == RT_DECL_PROTOCOL ? existential(s, std) : apply(s, std, t, NULL, context);
            Entry *en = find(s, name);
            if (en && sv_eq_cstr(b->as.named.name.name, s->e->module->name) && !find(s, s->e->module->name))
                return use_entry(s, en, t, NULL, context);
        }
        const RtType *base = resolve(s, b, context, false);
        if (!base) return NULL;
        if (base->kind == RT_TY_PARAM || base->kind == RT_TY_ASSOC) return assoc_member(s, base, name, context);
        Entry *outer = base->kind == RT_TY_NOMINAL ? entry_of(s, base->decl) : NULL;
        Entry *en = outer ? find(s, join(s, outer->name, name)) : NULL;
        if (en) return use_entry(s, en, t, base, context);
        rt_refuse(s->e, "unknown type '%s' in a qualified name", name);
        return NULL;
    }
    const RtType *p = find_param(s, t->as.named.name.name, context);
    if (p) return p;
    for (const RtDecl *d = context; d; d = outward(d)) {
        if (d->kind == RT_DECL_EXTENSION && d->extended) continue;
        if (d->kind == RT_DECL_PROTOCOL && declares_assoc(d, name))
            return assoc_member(s, rt_type_param(s->e, 0, 0), name, d);
        Entry *outer = d->kind == RT_DECL_MODULE || d->kind == RT_DECL_EXTENSION ? NULL : entry_of(s, d);
        Entry *en = outer ? find(s, join(s, outer->name, name)) : d->kind == RT_DECL_MODULE ? find(s, name) : NULL;
        if (en) return use_entry(s, en, t, NULL, context);
    }
    if (strcmp(name, "AnyObject") == 0) {
        RtType *any = ARENA_ALLOC(s->e->arena, RtType);
        any->kind = RT_TY_EXISTENTIAL;
        any->any_object = true;
        return any;
    }
    if (strcmp(name, "Void") == 0) {
        RtType *unit = ARENA_ALLOC(s->e->arena, RtType);
        unit->kind = RT_TY_TUPLE;
        return unit;
    }
    const RtDecl *std = rt_std_decl(s->e, name);
    if (!std) {
        rt_refuse(s->e, "unknown type '%s'", name);
        return NULL;
    }
    return std->kind == RT_DECL_PROTOCOL ? existential(s, std) : apply(s, std, t, NULL, context);
}

/* P & Q & C: one existential with everything the members bring. */
static const RtType *compose(RtSource *s, const AstType *t, const RtDecl *context) {
    RtType *r = ARENA_ALLOC(s->e->arena, RtType);
    r->kind = RT_TY_EXISTENTIAL;
    size_t cap = 0;
    const RtDecl **protos = NULL;
    for (uint32_t i = 0; i < t->as.comp.type_count; i++) {
        const RtType *m = resolve(s, t->as.comp.types[i], context, false);
        if (!m) return NULL;
        if (m->kind == RT_TY_NOMINAL && m->decl->kind == RT_DECL_CLASS && !r->superclass) {
            r->superclass = m;
            continue;
        }
        if (m->kind != RT_TY_EXISTENTIAL || m->nconstraints || (m->superclass && r->superclass)) {
            rt_refuse(s->e, "protocol composition with this member");
            return NULL;
        }
        if (m->superclass) r->superclass = m->superclass;
        r->any_object |= m->any_object;
        for (size_t k = 0; k < m->nprotos; k++) {
            bool seen = false;
            for (size_t j = 0; j < r->nprotos; j++) seen |= protos[j] == m->protos[k];
            if (seen) continue;
            protos = grown(s, (void *)protos, r->nprotos, &cap, sizeof(*protos));
            protos[r->nprotos++] = m->protos[k];
        }
        r->protos = protos;
    }
    size_t n = 0;       /* equal types have equal lists */
    for (size_t i = 0; i < r->nprotos; i++) {
        bool implied = rt_proto_is_implied(r, i);
        if (!implied) protos[n++] = protos[i];
    }
    r->nprotos = n;
    return r->superclass && !n ? r->superclass : r;     /* C & AnyObject is C */
}

/* In the tree, `@A inout (P) -> R` is a function whose one parameter is `@A inout (P)`. Give the attributes and the
 * specifier to the function. A real parameter of that form starts after the function type does. */
static const AstType *normalized(RtSource *s, const AstType *t) {
    if (t->kind != TYPE_FUNC || t->as.func.param_count != 1) return t;
    const AstType *p = t->as.func.params[0];
    if (p->kind != TYPE_ATTRIBUTED || p->loc.line != t->loc.line || p->loc.col != t->loc.col) return t;
    AstType *f = ARENA_ALLOC(s->e->arena, AstType), *a = ARENA_ALLOC(s->e->arena, AstType);
    *f = *t;
    *a = *p;
    const AstType *in = p->as.attributed.inner;
    if (in->kind != TYPE_TUPLE) return t;
    f->as.func.param_count = in->as.tuple.elem_count;
    f->as.func.params = ARENA_ALLOC_N(s->e->arena, AstType *, in->as.tuple.elem_count + 1u);
    for (uint32_t i = 0; i < in->as.tuple.elem_count; i++) f->as.func.params[i] = in->as.tuple.elems[i].type;
    a->as.attributed.inner = f;
    return a;
}

static const RtType *resolve_func(RtSource *s, const AstType *t, const RtDecl *context, bool noescape) {
    RtType *r = ARENA_ALLOC(s->e->arena, RtType);
    r->kind = RT_TY_FUNC;
    r->escaping = !noescape;
    r->async = t->as.func.is_async;
    r->throws = t->as.func.is_throws;
    if (t->as.func.throws_type && !(r->error = resolve(s, t->as.func.throws_type, context, false))) return NULL;
    RtElem *ps = ARENA_ALLOC_N(s->e->arena, RtElem, t->as.func.param_count ? t->as.func.param_count : 1u);
    for (uint32_t i = 0; i < t->as.func.param_count; i++) {
        const AstType *p = normalized(s, t->as.func.params[i]);
        ps[i].variadic = t->as.func.params[i]->is_variadic;
        while (p->kind == TYPE_ATTRIBUTED && p->as.attributed.specifier.len) {
            for (uint32_t k = 0; k < p->as.attributed.specifier_count; k++) {
                const StrView w = p->as.attributed.specifiers[k];
                if (sv_eq_cstr(w, "inout")) ps[i].ownership = RT_OWN_INOUT;
                else if (sv_eq_cstr(w, "__shared")) ps[i].ownership = RT_OWN_SHARED;
                else if (sv_eq_cstr(w, "borrowing")) ps[i].ownership = RT_OWN_DEFAULT;    /* which is what it says */
                else if (sv_eq_cstr(w, "consuming") || sv_eq_cstr(w, "__owned")) ps[i].ownership = RT_OWN_OWNED;
                else if (sv_eq_cstr(w, "isolated")) ps[i].isolated = true;
                else if (sv_eq_cstr(w, "sending")) ps[i].sending = true;
                else {
                    rt_refuse(s->e, "parameter specifier '%.*s'", (int)w.len, w.ptr);
                    return NULL;
                }
            }
            if (p->as.attributed.attrs.count) {
                AstType *rest = ARENA_ALLOC(s->e->arena, AstType);
                *rest = *p;
                rest->as.attributed.specifier = sv_empty();
                rest->as.attributed.specifier_count = 0;
                p = rest;
                break;
            }
            p = p->as.attributed.inner;
        }
        for (uint32_t k = 0; p->kind == TYPE_ATTRIBUTED && k < p->as.attributed.attrs.count; k++)
            if (sv_eq_cstr(attribute_name(&p->as.attributed.attrs.items[k]), "autoclosure")) ps[i].autoclosure = true;
        if (!(ps[i].type = resolve(s, p, context, true))) return NULL;
    }
    r->elems = ps;
    r->nelems = t->as.func.param_count;
    r->result = resolve(s, t->as.func.ret_type, context, false);
    return r->result ? r : NULL;
}

static const RtType *resolve_attributed(RtSource *s, const AstType *t, const RtDecl *context, bool noescape) {
    if (t->as.attributed.specifier.len) {
        rt_refuse(s->e, "'%.*s' in a type", (int)t->as.attributed.specifier.len, t->as.attributed.specifier.ptr);
        return NULL;
    }
    const AstAttrList *a = &t->as.attributed.attrs;
    const AstType *inner = t->as.attributed.inner;
    while (inner->kind == TYPE_TUPLE && inner->as.tuple.elem_count == 1 && !inner->as.tuple.elems[0].label.len)
        inner = inner->as.tuple.elems[0].type;
    for (uint32_t i = 0; i < a->count; i++)
        if (sv_eq_cstr(attribute_name(&a->items[i]), "escaping")) noescape = false;
    const RtType *r = inner->kind == TYPE_FUNC ? resolve_func(s, inner, context, noescape)
                                               : resolve(s, inner, context, noescape);
    if (!r) return NULL;
    RtType *n = ARENA_ALLOC(s->e->arena, RtType);
    *n = *r;
    for (uint32_t i = 0; i < a->count; i++) {
        StrView w = attribute_name(&a->items[i]);
        bool block = sv_eq_cstr(a->items[i].raw_args, "(block)"), c = sv_eq_cstr(a->items[i].raw_args, "(c)");
        if (sv_eq_cstr(w, "escaping") || sv_eq_cstr(w, "autoclosure") || sv_eq_cstr(w, "retroactive") ||
            sv_eq_cstr(w, "unchecked") || sv_eq_cstr(w, "preconcurrency")) continue;
        if (r->kind == RT_TY_FUNC && sv_eq_cstr(w, "Sendable")) n->sendable = true;
        else if (r->kind == RT_TY_FUNC && sv_eq_cstr(w, "MainActor")) {
            RtDecl *actor = ARENA_ALLOC(s->e->arena, RtDecl);
            RtDecl *module = ARENA_ALLOC(s->e->arena, RtDecl);
            module->kind = RT_DECL_MODULE;
            module->origin = RT_ORIGIN_EXTERNAL;
            module->name = "Swift";
            module->mangled = "Sc";         /* the concurrency library's types are mangled as ScM and so on */
            actor->kind = RT_DECL_CLASS;
            actor->origin = RT_ORIGIN_EXTERNAL;
            actor->access = RT_ACCESS_PUBLIC;
            actor->name = "MainActor";
            actor->mangled = "ScM";
            actor->parent = module;
            n->isolation = RT_ISO_GLOBAL_ACTOR;
            n->global_actor = rt_type_apply(s->e, actor, NULL, 0);
        } else if (r->kind == RT_TY_FUNC && sv_eq_cstr(w, "convention") && (block || c)) {
            n->convention = block ? RT_FN_BLOCK : RT_FN_C;
        } else {
            rt_refuse(s->e, "type attribute @%.*s%.*s on %s", (int)w.len, w.ptr, (int)a->items[i].raw_args.len,
                      a->items[i].raw_args.ptr, ast_type_kind_name(inner->kind));
            return NULL;
        }
    }
    return n;
}

static const RtType *std_apply(RtSource *s, const char *name, const RtType *a, const RtType *b) {
    const RtType *args[2] = { a, b };
    return a ? rt_type_apply(s->e, rt_std_decl(s->e, name), args, b ? 2u : 1u) : NULL;
}

static const RtType *resolve(RtSource *s, const AstType *t, const RtDecl *context, bool param_position) {
    if (!t) {
        rt_refuse(s->e, "a type is missing");
        return NULL;
    }
    t = normalized(s, t);
    switch (t->kind) {
    case TYPE_NAMED: return resolve_named(s, t, context);
    case TYPE_OPTIONAL:
    case TYPE_IUO: return std_apply(s, "Optional", resolve(s, t->as.unary.inner, context, false), NULL);
    case TYPE_ARRAY: return std_apply(s, "Array", resolve(s, t->as.unary.inner, context, false), NULL);
    case TYPE_DICT: {
        const RtType *k = resolve(s, t->as.dict.key, context, false);
        const RtType *v = k ? resolve(s, t->as.dict.value, context, false) : NULL;
        return v ? std_apply(s, "Dictionary", k, v) : NULL;
    }
    case TYPE_TUPLE: {
        if (t->as.tuple.elem_count == 1 && !t->as.tuple.elems[0].label.len &&
            t->as.tuple.elems[0].type->kind != TYPE_PACK_EXPANSION)
            return resolve(s, t->as.tuple.elems[0].type, context, param_position);
        RtType *r = ARENA_ALLOC(s->e->arena, RtType);
        RtElem *es = ARENA_ALLOC_N(s->e->arena, RtElem, t->as.tuple.elem_count ? t->as.tuple.elem_count : 1u);
        for (uint32_t i = 0; i < t->as.tuple.elem_count; i++) {
            StrView l = t->as.tuple.elems[i].label;
            if (l.len && !sv_eq_cstr(l, "_")) es[i].label = text(s, l);
            if (!(es[i].type = resolve(s, t->as.tuple.elems[i].type, context, false))) return NULL;
        }
        r->kind = RT_TY_TUPLE;
        r->elems = es;
        r->nelems = t->as.tuple.elem_count;
        return r;
    }
    case TYPE_FUNC: return resolve_func(s, t, context, param_position);
    case TYPE_ATTRIBUTED: return resolve_attributed(s, t, context, param_position);
    case TYPE_EXISTENTIAL: {
        const AstType *in = t->as.unary.inner;
        if (in->kind == TYPE_NAMED && in->as.named.generic_arg_count) {
            rt_refuse(s->e, "existential with primary associated types");
            return NULL;
        }
        const RtType *r = resolve(s, in, context, false);
        if (r && r->kind != RT_TY_EXISTENTIAL && r->kind != RT_TY_EXIST_METATYPE) {
            rt_refuse(s->e, "'any' before something that is no protocol");
            return NULL;
        }
        return r;
    }
    case TYPE_COMPOSITION: return compose(s, t, context);
    case TYPE_PACK_ELEMENT: return resolve(s, t->as.unary.inner, context, false);
    case TYPE_PACK_EXPANSION: {
        const RtType *pattern = resolve(s, t->as.unary.inner, context, false);
        if (!pattern) return NULL;
        RtType *r = ARENA_ALLOC(s->e->arena, RtType);
        r->kind = RT_TY_PACK_EXPANSION;
        r->result = pattern;
        return r;
    }
    case TYPE_ANY: return existential(s, NULL);
    case TYPE_SELF: {
        const RtDecl *d = nominal_context(context);
        if (d && d->kind == RT_DECL_PROTOCOL) return rt_type_param(s->e, 0, 0);
        if (d && d->kind != RT_DECL_MODULE && d->kind != RT_DECL_CLASS) return rt_type_of_decl(s->e, d);
        break;
    }
    case TYPE_METATYPE: {
        const RtType *b = resolve(s, t->as.metatype.base, context, false);
        if (!b) return NULL;
        RtType *r = ARENA_ALLOC(s->e->arena, RtType);
        /* `any P.Type` holds the type of any value; `(any P).Type` only that of the existential itself */
        bool any = b->kind == RT_TY_EXISTENTIAL && t->as.metatype.base->kind != TYPE_TUPLE &&
                   t->as.metatype.base->kind != TYPE_EXISTENTIAL;
        r->kind = any && !t->as.metatype.is_protocol ? RT_TY_EXIST_METATYPE : RT_TY_METATYPE;
        r->result = b;
        return r;
    }
    default: break;
    }
    rt_refuse(s->e, "type syntax '%s'", ast_type_kind_name(t->kind));
    return NULL;
}

const RtType *rt_source_type(RtSource *s, const AstType *t, const RtDecl *context) {
    return s->e->error ? NULL : resolve(s, t, context ? context : s->e->module, false);
}

const RtType *rt_source_parse_type(RtSource *s, const char *type, const RtDecl *context) {
    size_t n = strlen(type) + 24u;
    char *src = (char *)arena_alloc(s->e->arena, n, 1);
    snprintf(src, n, "typealias T = %s\n", type);
    ParseResult res;
    SourceFile *f = parse_source_file(s->e->arena, src, (uint32_t)strlen(src), &res);
    if (!f || !res.ok || f->decl_count != 1 || f->decls[0]->kind != DECL_TYPEALIAS) {
        rt_refuse(s->e, "cannot parse the type '%s'", type);
        return NULL;
    }
    return rt_source_type(s, f->decls[0]->as.alias_decl.aliased_type, context);
}

/* ---- Generic parameters and requirements ---- */

typedef struct { RtRequirement *v; size_t n, cap; } Reqs;

static void add_req(RtSource *s, Reqs *r, RtReqKind kind, const RtType *subject, const RtDecl *p, const RtType *type) {
    r->v = grown(s, r->v, r->n, &r->cap, sizeof(*r->v));
    RtRequirement *q = &r->v[r->n++];
    q->kind = kind;
    q->subject = subject;
    q->proto = p;
    q->type = type;
}

/* subject: bound. The bound is a protocol, a composition or a class. */
static bool add_bound(RtSource *s, Reqs *r, const RtType *subject, const AstType *bound, const RtDecl *context) {
    while (bound->kind == TYPE_TUPLE && bound->as.tuple.elem_count == 1) bound = bound->as.tuple.elems[0].type;
    if (bound->kind == TYPE_SUPPRESSED) return rt_refuse(s->e, "suppressed requirement");
    const RtType *b = resolve(s, bound, context, false);
    if (!b) return false;
    if (b->kind == RT_TY_NOMINAL && b->decl->kind == RT_DECL_CLASS) {
        add_req(s, r, RT_REQ_SUPERCLASS, subject, NULL, b);
        return true;
    }
    if (b->kind != RT_TY_EXISTENTIAL) return rt_refuse(s->e, "requirement that is no protocol or class");
    if (b->superclass) add_req(s, r, RT_REQ_SUPERCLASS, subject, NULL, b->superclass);
    if (b->any_object) add_req(s, r, RT_REQ_ANY_OBJECT, subject, NULL, NULL);
    for (size_t i = 0; i < b->nprotos; i++) add_req(s, r, RT_REQ_CONFORMS, subject, b->protos[i], NULL);
    return true;
}

static void set_reqs(RtDecl *d, const Reqs *r) {
    d->sig.reqs = r->v;
    d->sig.nreqs = r->n;
}

/* ~Copyable or ~Escapable, alone. */
static bool inverses(RtSource *s, const AstType *t, RtGenericParam *out) {
    const AstType *in = t && t->kind == TYPE_SUPPRESSED ? t->as.unary.inner : t;
    const char *name = in && in->kind == TYPE_NAMED && !in->as.named.base ? text(s, in->as.named.name.name) : "";
    if (strcmp(name, "Copyable") == 0) out->not_copyable = true;
    else if (strcmp(name, "Escapable") == 0) out->not_escapable = true;
    else return rt_refuse(s->e, "suppressed requirement '%s'", name);
    return true;
}

/* What a superclass bound says already needs no requirement of its own: T: C & P is T: C if C conforms to P. */
static bool drop_known_of_classes(RtSource *s, RtGenericSig *sig) {
    size_t n = 0;
    RtRequirement *v = ARENA_ALLOC_N(s->e->arena, RtRequirement, sig->nreqs + 1u);
    for (size_t i = 0; i < sig->nreqs; i++) {
        const RtRequirement *r = &sig->reqs[i];
        bool drop = false;
        for (size_t k = 0; k < sig->nreqs && !drop; k++) {
            const RtRequirement *c = &sig->reqs[k];
            if (k == i || c->kind != RT_REQ_SUPERCLASS || !rt_type_equal(c->subject, r->subject)) continue;
            if (r->kind != RT_REQ_CONFORMS && r->kind != RT_REQ_SUPERCLASS) continue;
            if (r->kind == RT_REQ_SUPERCLASS && rt_type_equal(c->type, r->type)) continue;
            for (const RtType *t = c->type; t && !drop;) {
                const RtDecl *d = t->decl;
                Entry *en = entry_of(s, d);
                if (r->kind == RT_REQ_SUPERCLASS && d == r->type->decl) {
                    if (d->sig.ndepths) return rt_refuse(s->e, "two generic superclasses for one parameter");
                    drop = true;
                    break;
                }
                if (r->kind == RT_REQ_CONFORMS && r->proto->is_marker) break;
                if (!en || d->is_actor) {
                    if (r->kind == RT_REQ_SUPERCLASS) break;
                    return rt_refuse(s->e, "protocol next to superclass '%s', whose conformances are not known", d->name);
                }
                const RtType *up = NULL;
                for (size_t x = 0; x <= en->nexts && !drop; x++) {
                    const AstDecl *a = x ? en->exts[x - 1u] : en->ast;
                    for (uint32_t j = 0; j < a->as.type_decl.inherit_count && !drop; j++) {
                        if (a->as.type_decl.inherits[j]->kind == TYPE_SUPPRESSED) continue;
                        const RtType *to = resolve(s, a->as.type_decl.inherits[j], d, false);
                        if (!to) return false;
                        if (to->kind == RT_TY_NOMINAL && to->decl->kind == RT_DECL_CLASS) up = to;
                        for (size_t p = 0; to->kind == RT_TY_EXISTENTIAL && r->kind == RT_REQ_CONFORMS && p < to->nprotos; p++)
                            drop |= to->protos[p] == r->proto || rt_protocol_inherits(to->protos[p], r->proto);
                        if (drop && a->as.type_decl.where_clause.req_count)
                            return rt_refuse(s->e, "conditional conformance of superclass '%s'", d->name);
                    }
                }
                t = up;
            }
        }
        if (drop && r->kind == RT_REQ_CONFORMS)
            for (size_t k = 0; k < sig->nreqs; k++)
                for (int side = 0; side < 2; side++)
                    for (const RtType *t = side ? sig->reqs[k].type : sig->reqs[k].subject; t && t->kind == RT_TY_ASSOC; t = t->result)
                        if (rt_type_equal(t->result, r->subject)) return rt_refuse(s->e, "requirement on a member of a class");
        if (!drop) v[n++] = *r;
    }
    sig->reqs = v;
    sig->nreqs = n;
    return true;
}

/* Fill in the signature of a type: its parents' part, then its own parameters, then the requirements. */
static bool resolve_params(RtSource *s, Entry *en) {
    if (en->resolved_params || en->ast->kind == DECL_TYPEALIAS) return true;
    en->resolved_params = true;
    RtDecl *d = en->decl;
    const AstDecl *a = en->ast;
    const RtDecl *up = nominal_context(d->parent);
    Entry *parent = up ? entry_of(s, up) : NULL;
    if (parent && !resolve_params(s, parent)) return false;
    size_t depths = parent ? parent->decl->sig.ndepths : 0;
    uint32_t n = a->as.type_decl.generics.param_count;
    en->depth = (unsigned)depths;
    en->nparams = n;
    if (d->kind == RT_DECL_PROTOCOL) return n ? rt_refuse(s->e, "generic protocol") : true;
    StrView *names = ARENA_ALLOC_N(s->e->arena, StrView, n ? n : 1u);
    unsigned *per = ARENA_ALLOC_N(s->e->arena, unsigned, depths + 1u);
    for (size_t i = 0; i < depths; i++) per[i] = parent->decl->sig.params_per_depth[i];
    bool special = false;
    for (uint32_t i = 0; i < n; i++) {
        const AstGenericParam *p = &a->as.type_decl.generics.params[i];
        const AstType *c = p->constraint;
        bool inverse = c && c->kind == TYPE_SUPPRESSED;
        if (p->attrs.count || (p->is_pack && inverse))
            return rt_refuse(s->e, "generic parameter '%.*s'", (int)p->name.name.len, p->name.name.ptr);
        names[i] = p->name.name;
        special |= p->is_pack || p->is_suppressed || inverse;
    }
    if (special || (parent && parent->decl->sig.params)) {
        size_t above = parent ? rt_sig_param_count(&parent->decl->sig) : 0;
        RtGenericParam *ps = ARENA_ALLOC_N(s->e->arena, RtGenericParam, above + n + 1u);
        for (size_t i = 0; parent && parent->decl->sig.params && i < above; i++) ps[i] = parent->decl->sig.params[i];
        for (uint32_t i = 0; i < n; i++) {
            const AstGenericParam *p = &a->as.type_decl.generics.params[i];
            ps[above + i].is_pack = p->is_pack;
            if ((p->is_suppressed || (p->constraint && p->constraint->kind == TYPE_SUPPRESSED)) &&
                !inverses(s, p->constraint, &ps[above + i])) return false;
        }
        d->sig.params = ps;
    }
    en->params = names;
    if (n) per[depths] = n;
    d->sig.params_per_depth = per;
    d->sig.ndepths = depths + (n ? 1u : 0u);
    Reqs r = { 0 };
    for (size_t i = 0; parent && i < parent->decl->sig.nreqs; i++) {
        const RtRequirement *q = &parent->decl->sig.reqs[i];
        add_req(s, &r, q->kind, q->subject, q->proto, q->type);
    }
    set_reqs(d, &r);
    for (uint32_t i = 0; i < n; i++) {
        const AstType *c = a->as.type_decl.generics.params[i].constraint;
        if (c && c->kind != TYPE_SUPPRESSED && !add_bound(s, &r, rt_type_param(s->e, en->depth, i), c, d)) return false;
        set_reqs(d, &r);
    }
    for (uint32_t i = 0; i < a->as.type_decl.where_clause.req_count; i++) {
        const AstGenericReq *q = &a->as.type_decl.where_clause.reqs[i];
        const RtType *lhs = resolve(s, q->lhs, d, false);
        if (!lhs) return false;
        if (q->kind == REQ_CONFORM) {
            if (!add_bound(s, &r, lhs, q->rhs, d)) return false;
        } else {
            const RtType *rhs = resolve(s, q->rhs, d, false);
            if (!rhs) return false;
            bool swap = lhs->kind != RT_TY_PARAM && lhs->kind != RT_TY_ASSOC;
            add_req(s, &r, RT_REQ_SAME_TYPE, swap ? rhs : lhs, NULL, swap ? lhs : rhs);
        }
        set_reqs(d, &r);
    }
    return drop_known_of_classes(s, &d->sig) && rt_sig_canonicalize(s->e, &d->sig);
}

/* What a protocol demands of its associated types. All names of associated types are known by now. */
static bool resolve_demands(RtSource *s, Entry *en) {
    RtDecl *d = en->decl;
    const AstDecl *a = en->ast;
    Reqs r = { 0 };
    const RtType *self = rt_type_param(s->e, 0, 0);
    for (uint32_t i = 0; i <= a->as.type_decl.member_count; i++) {
        const AstWhereClause *w = &a->as.type_decl.where_clause;
        if (i < a->as.type_decl.member_count) {
            const AstDecl *m = a->as.type_decl.members[i];
            if (m->kind != DECL_ASSOCIATEDTYPE) continue;
            const RtType *t = assoc_member(s, self, text(s, m->as.alias_decl.name.name), d);
            if (!t) return false;
            for (uint32_t k = 0; k < m->as.alias_decl.inherit_count; k++)
                if (!add_bound(s, &r, t, m->as.alias_decl.inherits[k], d)) return false;
            w = &m->as.alias_decl.where_clause;
        }
        for (uint32_t k = 0; k < w->req_count; k++) {
            const RtType *lhs = resolve(s, w->reqs[k].lhs, d, false);
            if (!lhs) return false;
            if (w->reqs[k].kind == REQ_CONFORM) {
                if (!add_bound(s, &r, lhs, w->reqs[k].rhs, d)) return false;
            } else {
                const RtType *rhs = resolve(s, w->reqs[k].rhs, d, false);
                if (!rhs) return false;
                add_req(s, &r, RT_REQ_SAME_TYPE, lhs, NULL, rhs);
            }
        }
        set_reqs(d, &r);
    }
    /* only what others demand makes a demand redundant, so the protocol has none of its own meanwhile */
    RtGenericSig sig = d->sig;
    d->sig.nreqs = 0;
    bool ok = rt_sig_canonicalize(s->e, &sig);
    d->sig = sig;
    return ok;
}

/* ---- Members ---- */

static bool is_stored(const AstPatternBinding *b) {
    for (uint32_t i = 0; i < b->accessor_count; i++)
        if (!sv_eq_cstr(b->accessors[i].kind, "willSet") && !sv_eq_cstr(b->accessors[i].kind, "didSet")) return false;
    return true;
}

static const RtType *literal_type(RtSource *s, const AstExpr *x) {
    if (!x) return NULL;
    switch (x->kind) {
    case EXPR_INT: return rt_std_type(s->e, "Int");
    case EXPR_FLOAT: return rt_std_type(s->e, "Double");
    case EXPR_BOOL: return rt_std_type(s->e, "Bool");
    case EXPR_STRING:
    case EXPR_STRING_INTERP: return rt_std_type(s->e, "String");
    default: return NULL;
    }
}

static bool resolve_fields(RtSource *s, Entry *en) {
    RtDecl *d = en->decl;
    RtField *fs = NULL;
    size_t cap = 0;
    for (uint32_t i = 0; i < en->ast->as.type_decl.member_count; i++) {
        const AstDecl *m = en->ast->as.type_decl.members[i];
        if ((m->kind != DECL_VAR && m->kind != DECL_LET) || (m->mods & (MOD_STATIC | MOD_CLASS))) continue;
        const AstPatternBinding *bs = m->as.var_decl.bindings;
        uint32_t n = m->as.var_decl.binding_count;
        for (uint32_t k = 0; k < n; k++) {
            if (!is_stored(&bs[k])) continue;
            if (!check_attributes(s, &m->attrs, en->name)) return false;
            const AstPattern *p = bs[k].pattern;
            if (!p || p->kind != PAT_IDENT) return rt_refuse(s->e, "stored property pattern in '%s'", en->name);
            fs = grown(s, fs, d->nfields, &cap, sizeof(*fs));
            RtField *f = &fs[d->nfields];
            f->name = text(s, p->as.ident.name);
            f->is_var = m->kind == DECL_VAR;
            /* `var a, b: Int`: the type follows the last name */
            const AstType *t = bs[k].type;
            for (uint32_t j = k + 1u; !t && !bs[k].init && j < n && !bs[j - 1u].init; j++) t = bs[j].type;
            f->type = t ? resolve(s, t, d, false) : literal_type(s, bs[k].init);
            if (f->type && f->type->kind == RT_TY_PACK_EXPANSION) {
                /* the parser leaves out the parentheses of `(repeat each T)`; nothing else is a valid type here */
                RtType *tuple = ARENA_ALLOC(s->e->arena, RtType);
                RtElem *only = ARENA_ALLOC(s->e->arena, RtElem);
                only->type = f->type;
                tuple->kind = RT_TY_TUPLE;
                tuple->elems = only;
                tuple->nelems = 1;
                f->type = tuple;
            }
            if (s->e->error) return false;
            if (!f->type) return rt_refuse(s->e, "type of '%s.%s' has to be inferred", en->name, f->name);
            f->ref = m->mods & MOD_WEAK ? RT_REF_WEAK : m->mods & MOD_UNOWNED_UNSAFE ? RT_REF_UNMANAGED
                   : m->mods & (MOD_UNOWNED | MOD_UNOWNED_SAFE) ? RT_REF_UNOWNED : RT_REF_STRONG;
            if (m->mods & MOD_LAZY) {
                size_t len = strlen(f->name) + 24u;
                char *name = (char *)arena_alloc(s->e->arena, len, 1);
                snprintf(name, len, "$__lazy_storage_$_%s", f->name);
                f->name = name;
                f->discriminator = en->discriminator;
                f->type = std_apply(s, "Optional", f->type, NULL);
                f->is_var = true;
            }
            d->nfields++;
        }
    }
    d->fields = fs;
    return true;
}

static bool resolve_cases(RtSource *s, Entry *en) {
    RtDecl *d = en->decl;
    RtCase *cs = NULL;
    size_t cap = 0;
    bool all_indirect = en->ast->mods & MOD_INDIRECT;
    for (uint32_t i = 0; i < en->ast->as.type_decl.member_count; i++) {
        const AstDecl *m = en->ast->as.type_decl.members[i];
        if (m->kind != DECL_ENUM_CASE) continue;
        for (uint32_t k = 0; k < m->as.enum_case.elem_count; k++) {
            const AstEnumCaseElem *el = &m->as.enum_case.elems[k];
            cs = grown(s, cs, d->ncases, &cap, sizeof(*cs));
            RtCase *c = &cs[d->ncases];
            c->name = text(s, el->name.name);
            if (el->assoc_count) {
                c->indirect = all_indirect || m->as.enum_case.is_indirect || (m->mods & MOD_INDIRECT);
                RtElem *es = ARENA_ALLOC_N(s->e->arena, RtElem, el->assoc_count);
                for (uint32_t j = 0; j < el->assoc_count; j++) {
                    const AstParam *p = &el->assoc_params[j];
                    StrView label = p->label.len ? p->label : sv_empty();
                    if (label.len && !sv_eq_cstr(label, "_")) es[j].label = text(s, label);
                    if (p->is_variadic) return rt_refuse(s->e, "%s.%s: variadic case", d->name, c->name);
                    if (!(es[j].type = resolve(s, p->type, d, false))) return false;
                }
                if (el->assoc_count == 1 && !es[0].label) {
                    c->payload = es[0].type;
                    c->tuple_value = c->payload->kind == RT_TY_TUPLE;
                } else {
                    RtType *t = ARENA_ALLOC(s->e->arena, RtType);
                    t->kind = RT_TY_TUPLE;
                    t->elems = es;
                    t->nelems = el->assoc_count;
                    c->payload = t;
                }
            }
            d->ncases++;
        }
    }
    d->cases = cs;
    return true;
}

static bool resolve_class(RtSource *s, Entry *en) {
    if (!en->ast->as.type_decl.inherit_count) return true;
    /* only the first entry can be a superclass; a name that is unknown here may well be one */
    const RtType *t = resolve(s, en->ast->as.type_decl.inherits[0], en->decl, false);
    if (!t) return false;
    if (t->kind == RT_TY_NOMINAL && t->decl->kind == RT_DECL_CLASS) en->decl->superclass = t;
    return true;
}

/* `struct S: ~Copyable` */
static bool resolve_inverses(RtSource *s, Entry *en) {
    RtGenericParam p = { 0 };
    for (uint32_t i = 0; i < en->ast->as.type_decl.inherit_count; i++) {
        const AstType *t = en->ast->as.type_decl.inherits[i];
        if (t->kind == TYPE_SUPPRESSED && !inverses(s, t, &p)) return false;
    }
    en->decl->not_copyable = p.not_copyable;
    en->decl->not_escapable = p.not_escapable;
    return true;
}

static bool resolve_protocol(RtSource *s, Entry *en) {
    RtDecl *d = en->decl;
    const AstDecl *a = en->ast;
    size_t n = 0;
    for (uint32_t i = 0; i < a->as.type_decl.member_count; i++) n += a->as.type_decl.members[i]->kind == DECL_ASSOCIATEDTYPE;
    const char **names = ARENA_ALLOC_N(s->e->arena, const char *, n ? n : 1u);
    for (uint32_t i = 0; i < a->as.type_decl.member_count; i++)
        if (a->as.type_decl.members[i]->kind == DECL_ASSOCIATEDTYPE)
            names[d->nassoc++] = text(s, a->as.type_decl.members[i]->as.alias_decl.name.name);
    d->assoc_names = names;
    const RtDecl **up = NULL;
    size_t cap = 0;
    for (uint32_t i = 0; i < a->as.type_decl.inherit_count; i++) {
        const RtType *t = resolve(s, a->as.type_decl.inherits[i], d, false);
        if (!t) return false;
        if (t->kind != RT_TY_EXISTENTIAL || t->superclass)
            return rt_refuse(s->e, "protocol '%s' that requires a class", en->name);
        d->class_bound |= t->any_object;
        for (size_t k = 0; k < t->nprotos; k++) {
            up = grown(s, (void *)up, d->ninherited, &cap, sizeof(*up));
            up[d->ninherited++] = t->protos[k];
            d->inherited = up;      /* the next name is looked up in what is there so far */
        }
    }
    return true;
}

/* An actor or a class-bound protocol above makes a protocol class-bound. */
static bool class_bound(const RtDecl *p, unsigned depth) {
    if (p->class_bound) return true;
    for (size_t i = 0; depth < 64 && i < p->ninherited; i++)
        if (class_bound(p->inherited[i], depth + 1u)) return true;
    return false;
}

bool rt_source_resolve(RtSource *s) {
    if (s->e->error) return false;
    /* types nested in extensions; an extension may itself extend such a type, so repeat while something is found */
    size_t left = s->nexts;
    bool *done = ARENA_ALLOC_N(s->e->arena, bool, left ? left : 1u);
    for (bool progress = true; progress && left;) {
        progress = false;
        for (size_t i = 0; i < s->nexts; i++) {
            if (done[i]) continue;
            const AstDecl *a = s->exts[i].ast;
            bool nests = false;
            for (uint32_t k = 0; k < a->as.type_decl.member_count; k++) {
                const AstDecl *m = a->as.type_decl.members[k];
                nests |= is_type_decl(m) || m->kind == DECL_TYPEALIAS;
            }
            const char *name = "";
            for (const AstType *t = a->as.type_decl.ext_type; t; t = t->kind == TYPE_NAMED ? t->as.named.base : NULL) {
                if (t->kind != TYPE_NAMED) return !nests || rt_refuse(s->e, "types nested in this extension");
                const char *part = text(s, t->as.named.name.name);
                name = *name ? join(s, part, name) : part;
            }
            Entry *en = find(s, name);
            if (nests && !en) continue;
            done[i] = progress = true;
            left--;
            if (en && a->as.type_decl.inherit_count) {
                en->exts = grown(s, en->exts, en->nexts, &en->exts_cap, sizeof(*en->exts));
                en->exts[en->nexts++] = a;
            }
            for (uint32_t k = 0; en && k < a->as.type_decl.inherit_count; k++) {
                const AstType *t = a->as.type_decl.inherits[k];
                if (t->kind != TYPE_NAMED) continue;
                const char *to = text(s, t->as.named.name.name);
                en->decl->maybe_copyable |= strcmp(to, "Copyable") == 0;
                en->decl->maybe_escapable |= strcmp(to, "Escapable") == 0;
            }
            if (!nests) continue;
            if (a->as.type_decl.where_clause.req_count)
                return rt_refuse(s->e, "types nested in a constrained extension of '%s'", name);
            RtDecl *x = ARENA_ALLOC(s->e->arena, RtDecl);
            x->kind = RT_DECL_EXTENSION;
            x->origin = s->exts[i].origin;
            x->parent = s->e->module;
            x->extended = en->decl;
            RtAccess given = access_of(a->mods, RT_ACCESS_INTERNAL);
            for (uint32_t k = 0; k < a->as.type_decl.member_count; k++)
                if (!collect(s, a->as.type_decl.members[k], x, name, s->exts[i].origin, s->exts[i].discriminator, given))
                    return false;
        }
    }
    if (left) return rt_refuse(s->e, "types nested in an extension of a type from another module");
    /* `entries` does not move any more */
    for (size_t i = 0; i < s->ntypes; i++)
        if (s->entries[s->types[i]].decl->kind == RT_DECL_PROTOCOL && !resolve_protocol(s, &s->entries[s->types[i]]))
            return false;
    for (size_t i = 0; i < s->ntypes; i++) {
        RtDecl *d = s->entries[s->types[i]].decl;
        if (d->kind == RT_DECL_PROTOCOL) d->class_bound = class_bound(d, 0);
    }
    for (size_t i = 0; i < s->ntypes; i++)
        if (s->entries[s->types[i]].decl->kind == RT_DECL_PROTOCOL && !resolve_demands(s, &s->entries[s->types[i]]))
            return false;
    for (size_t i = 0; i < s->ntypes; i++)
        if (!resolve_params(s, &s->entries[s->types[i]])) return false;
    for (size_t i = 0; i < s->ntypes; i++) {
        Entry *en = &s->entries[s->types[i]];
        RtDecl *d = en->decl;
        for (const RtDecl *p = d->parent; p; p = p->parent)
            if (p->kind == RT_DECL_EXTENSION && p->extended->sig.ndepths && !d->sig.ndepths)
                return rt_refuse(s->e, "signature of '%s'", en->name);
        if (d->kind == RT_DECL_CLASS && !resolve_class(s, en)) return false;
        if ((d->kind == RT_DECL_STRUCT || d->kind == RT_DECL_ENUM) && !resolve_inverses(s, en)) return false;
        if ((d->kind == RT_DECL_CLASS || d->kind == RT_DECL_STRUCT) && !resolve_fields(s, en)) return false;
        if (d->kind == RT_DECL_ENUM && !resolve_cases(s, en)) return false;
    }
    return true;
}

/* ---- Lookup ---- */

size_t rt_source_count(const RtSource *s) { return s->ntypes; }
const RtDecl *rt_source_decl(const RtSource *s, size_t i) { return s->entries[s->types[i]].decl; }
const AstDecl *rt_source_ast(const RtSource *s, size_t i) { return s->entries[s->types[i]].ast; }

const RtDecl *rt_source_find(const RtSource *s, const char *name) {
    const Entry *en = find(s, name);
    return en && en->ast->kind != DECL_TYPEALIAS ? en->decl : NULL;
}
