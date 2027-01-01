/* Derived Encodable and Decodable: encode(to:), init(from:) and the enums of coding keys, as syntax trees.
 *
 * A struct or class uses one keyed container. The keys, not the properties, give the order. An enum uses a container
 * with one key for its case, and in it a nested container with the associated values. Names of the standard library
 * are written with their module, so that a declaration with the same name cannot change what the members do. */

#include "conf_synth.h"
#include <inttypes.h>
#include <stdio.h>
#include <string.h>

#define PASS "codable"

/* ---- Names ---- */

typedef struct {
    StrView name;
    void *value;            /* NULL: free slot */
    bool unclear;           /* declared twice, or in a `#if` */
} NameSlot;

typedef struct {
    NameSlot *slots;
    uint32_t count, cap;    /* cap is a power of two, or 0 */
} NameMap;

static NameSlot *name_slot(NameSlot *slots, uint32_t cap, StrView name) {
    uint32_t i = sv_hash(name) & (cap - 1);
    while (slots[i].value && !sv_eq(slots[i].name, name)) i = (i + 1) & (cap - 1);
    return &slots[i];
}

static void name_add(Arena *a, NameMap *m, StrView name, void *value, bool unclear) {
    if ((m->count + 1) * 2 > m->cap) {
        uint32_t cap = m->cap ? m->cap * 2 : 16;
        NameSlot *slots = ARENA_ALLOC_N(a, NameSlot, cap);
        for (uint32_t i = 0; i < m->cap; i++) {
            if (m->slots[i].value) *name_slot(slots, cap, m->slots[i].name) = m->slots[i];
        }
        m->slots = slots;
        m->cap = cap;
    }
    NameSlot *s = name_slot(m->slots, m->cap, name);
    if (s->value) {
        s->unclear = true;
        return;
    }
    *s = (NameSlot){ .name = name, .value = value, .unclear = unclear };
    m->count++;
}

static const NameSlot *name_find(const NameMap *m, StrView name) {
    if (m->cap == 0) return NULL;
    const NameSlot *s = name_slot(m->slots, m->cap, name);
    return s->value ? s : NULL;
}

/* ---- One derivation ---- */

/* A type that is declared in the subject, and where. */
typedef struct {
    AstDecl *decl, *home;
} Nested;

/* One key of a container and what it stands for: a stored property or an associated value. */
typedef struct {
    AstIdent key;               /* empty name: it has no key */
    AstIdent property;
    const AstType *type;        /* without the optional */
    bool optional;
    bool decoded;
    const AstExpr *otherwise;   /* default value of an associated value */
    const AstPatternBinding *binding;
    const AstDecl *decl;        /* of a property */
} Coded;

typedef struct {
    DsCtx *c;
    const ConfFacts *facts;
    const ConfSubject *s;
    ConfDerived *out;
    SrcLoc loc;
    bool encode;
    NameMap nested;             /* name -> Nested */
    NameMap generics;           /* parameters of the type itself */
    NameMap outer_types;        /* types and typealiases declared directly in enclosing types */
    NameMap outer_generics;     /* generic parameters of enclosing types */
    bool outer_unclear;         /* an enclosing type has a `#if` or macro member */
    const char *container, *nested_container, *only_key, *all_keys, *coder;    /* names in the derived body */
} Work;

static bool refuse(const Work *w, SrcLoc loc, const char *why) { return ds_refuse(w->c, PASS, loc, why); }

static bool refuse_name(const Work *w, SrcLoc loc, const char *before, StrView name, const char *after) {
    size_t size = strlen(before) + name.len + strlen(after) + 3;
    char *text = (char *)arena_alloc(w->c->arena, size, 1);
    snprintf(text, size, "%s`%.*s`%s", before, (int)name.len, name.ptr, after);
    return ds_refuse(w->c, PASS, loc, text);
}

static bool is_type_like(const AstDecl *d) {
    return d->kind == DECL_STRUCT || d->kind == DECL_CLASS || d->kind == DECL_ACTOR || d->kind == DECL_ENUM ||
           d->kind == DECL_PROTOCOL;
}

static void scan_members(Work *w, AstDecl *home, AstDecl *const *members, uint32_t count, bool conditional) {
    for (uint32_t i = 0; i < count; i++) {
        AstDecl *d = members[i];
        if (!d) continue;
        if (d->kind == DECL_IF_CONFIG) {
            for (uint32_t k = 0; k < d->as.if_config.clause_count; k++) {
                const AstIfConfigClause *cl = &d->as.if_config.clauses[k];
                scan_members(w, home, cl->decls, cl->decl_count, true);
            }
        } else if (is_type_like(d) || d->kind == DECL_TYPEALIAS) {
            Nested *n = ARENA_ALLOC(w->c->arena, Nested);
            *n = (Nested){ .decl = d, .home = home };
            StrView name = d->kind == DECL_TYPEALIAS ? d->as.alias_decl.name.name : d->as.type_decl.name.name;
            name_add(w->c->arena, &w->nested, name, n, conditional);
        }
    }
}

static void scan_outer(Work *w, AstDecl *const *members, uint32_t count) {
    for (uint32_t i = 0; i < count; i++) {
        AstDecl *d = members[i];
        if (!d) continue;
        if (d->kind == DECL_IF_CONFIG) {
            w->outer_unclear = true;
            for (uint32_t k = 0; k < d->as.if_config.clause_count; k++) {
                const AstIfConfigClause *cl = &d->as.if_config.clauses[k];
                scan_outer(w, cl->decls, cl->decl_count);
            }
        } else if (is_type_like(d) || d->kind == DECL_TYPEALIAS) {
            StrView name = d->kind == DECL_TYPEALIAS ? d->as.alias_decl.name.name : d->as.type_decl.name.name;
            name_add(w->c->arena, &w->outer_types, name, d, false);
        }
    }
}

static bool begin(Work *w, DsCtx *c, const ConfFacts *f, const ConfSubject *s, ConfDerived *out, bool encode) {
    memset(w, 0, sizeof(*w));
    w->c = c;
    w->facts = f;
    w->s = s;
    w->out = out;
    w->encode = encode;
    w->loc = s->decl->loc;
    scan_members(w, s->decl, s->decl->as.type_decl.members, s->decl->as.type_decl.member_count, false);
    for (uint32_t i = 0; i < s->extension_count; i++) {
        AstDecl *e = s->extensions[i];
        scan_members(w, e, e->as.type_decl.members, e->as.type_decl.member_count, false);
    }
    const AstGenericClause *g = &s->decl->as.type_decl.generics;
    for (uint32_t i = 0; i < g->param_count; i++) {
        name_add(c->arena, &w->generics, g->params[i].name.name, &g->params[i], false);
    }
    for (uint32_t p = 0; p < s->parent_count; p++) {
        const AstDecl *pd = s->parents[p];
        if (!pd) continue;
        scan_outer(w, pd->as.type_decl.members, pd->as.type_decl.member_count);
        const AstGenericClause *pg = &pd->as.type_decl.generics;
        for (uint32_t i = 0; i < pg->param_count; i++) {
            name_add(c->arena, &w->outer_generics, pg->params[i].name.name, &pg->params[i], false);
        }
    }
    if (name_find(&w->nested, sv_from_cstr("Swift"))) return refuse(w, w->loc, "a type hides the module `Swift`");
    return true;
}

/* ---- Nodes ---- */

/* Names that mean something else after a dot unless they are in backticks. */
static AstIdent plain_ident(AstIdent id, SrcLoc loc) {
    static const char *const k_special[] = { "self", "init", "Type", "Protocol" };
    AstIdent out = ds_id(id.name, loc);
    out.backticked = id.backticked;
    for (size_t i = 0; i < sizeof(k_special) / sizeof(k_special[0]); i++) {
        if (sv_eq_cstr(id.name, k_special[i])) out.backticked = true;
    }
    return out;
}

static AstExpr *name(const Work *w, const char *text) { return ds_ident(w->c, sv_from_cstr(text), w->loc); }

static AstExpr *member(const Work *w, AstExpr *base, const char *text) { return ds_member(w->c, base, text, w->loc); }

static AstExpr *member_id(const Work *w, AstExpr *base, AstIdent id) {
    AstExpr *e = ds_member_sv(w->c, base, id.name, w->loc);
    e->as.member.member = plain_ident(id, w->loc);
    return e;
}

static AstExpr *standard(const Work *w, const char *text) { return member(w, name(w, "Swift"), text); }

static AstExpr *try_(const Work *w, AstExpr *e) {
    AstExpr *t = ds_expr(w->c, EXPR_TRY, w->loc);
    t->as.try_expr.expr = e;
    return t;
}

static AstExpr *call2(const Work *w, AstExpr *callee, const char *l1, AstExpr *a1, const char *l2, AstExpr *a2) {
    const char *labels[2] = { l1, l2 };
    AstExpr *args[2] = { a1, a2 };
    return ds_call(w->c, callee, labels, args, 2, w->loc);
}

/* `Keys.self` and `Keys.key` */
static AstExpr *keys_type(const Work *w, StrView keys) {
    return member(w, ds_ident(w->c, keys, w->loc), "self");
}

/* A case of an enum. After a type, `Type`, `Protocol` and `self` mean the type, also in backquotes. */
static AstExpr *case_of(const Work *w, StrView type, AstIdent id) {
    if (!sv_eq_cstr(id.name, "Type") && !sv_eq_cstr(id.name, "Protocol") && !sv_eq_cstr(id.name, "self")) {
        return member_id(w, ds_ident(w->c, type, w->loc), id);
    }
    AstExpr *e = ds_expr(w->c, EXPR_IMPLICIT_MEMBER, w->loc);
    e->as.ident = plain_ident(id, w->loc);
    return e;
}

static AstExpr *key_of(const Work *w, StrView keys, AstIdent key) {
    return case_of(w, keys, key);
}

static AstType *standard_type(const Work *w, const char *text) {
    AstType *t = ds_named_type(w->c, sv_from_cstr(text), NULL, 0, w->loc);
    t->as.named.base = ds_named_type(w->c, sv_from_cstr("Swift"), NULL, 0, w->loc);
    return t;
}

static void push_let(const Work *w, DsVec *body, bool is_var, const char *text, AstExpr *init) {
    ds_push(w->c, body, ds_decl_stmt(w->c, ds_var(w->c, is_var, sv_from_cstr(text), NULL, init, w->loc)));
}

static StrView attr_name(const AstAttr *a) {
    bool at = a->name.len > 0 && a->name.ptr[0] == '@';
    return at ? sv_make(a->name.ptr + 1, a->name.len - 1) : a->name;
}

static const AstAttr *find_attr(const AstDecl *d, const char *text) {
    for (uint32_t i = 0; i < d->attrs.count; i++) {
        if (sv_eq_cstr(attr_name(&d->attrs.items[i]), text)) return &d->attrs.items[i];
    }
    return NULL;
}

static bool has_global_actor(const Work *w, const AstDecl *d) {
    for (uint32_t i = 0; i < d->attrs.count; i++) {
        if (conf_is_global_actor(w->c, &d->attrs.items[i])) return true;
    }
    return false;
}

static bool is_standard_name(const AstType *t, const char *text);
static ConfAnswer conforms(const Work *w, const AstType *t, const char *proto);

static bool names_this_protocol(const Work *w, const AstType *t) {
    const char *proto = w->encode ? "Encodable" : "Decodable";
    while (t && t->kind == TYPE_ATTRIBUTED) t = t->as.attributed.inner;
    if (!t) return false;
    if (t->kind == TYPE_COMPOSITION) {
        for (uint32_t i = 0; i < t->as.comp.type_count; i++) {
            if (names_this_protocol(w, t->as.comp.types[i])) return true;
        }
        return false;
    }
    return is_standard_name(t, proto) || is_standard_name(t, "Codable") || conforms(w, t, proto) == CONF_YES;
}

/* `struct S: @MainActor Codable`: the members then have the isolation of the type. */
static bool conformance_is_isolated(const Work *w) {
    const AstDecl *d = w->out->where;
    for (uint32_t i = 0; i < d->as.type_decl.inherit_count; i++) {
        const AstType *t = d->as.type_decl.inherits[i];
        bool actor = false;
        for (const AstType *cur = t; cur && cur->kind == TYPE_ATTRIBUTED; cur = cur->as.attributed.inner) {
            for (uint32_t k = 0; k < cur->as.attributed.attrs.count; k++) {
                if (conf_is_global_actor(w->c, &cur->as.attributed.attrs.items[k])) actor = true;
            }
        }
        if (actor && names_this_protocol(w, t)) return true;
    }
    return false;
}

/* `struct S: nonisolated Decodable` or `nonisolated extension S: Decodable`, including under `-default-isolation MainActor`. */
static bool conformance_is_nonisolated(const Work *w) {
    const AstDecl *d = w->out->where;
    if (d->kind == DECL_EXTENSION && (d->mods & MOD_NONISOLATED)) return true;
    for (uint32_t i = 0; i < d->as.type_decl.inherit_count; i++) {
        const AstType *t = d->as.type_decl.inherits[i];
        bool noniso = false;
        for (const AstType *cur = t; cur && cur->kind == TYPE_ATTRIBUTED; cur = cur->as.attributed.inner) {
            if (ast_has_specifier(cur, "nonisolated")) noniso = true;
        }
        if (noniso && names_this_protocol(w, t)) return true;
    }
    return false;
}

static bool where_is_nested(const Work *w) {
    const AstDecl *e = w->out->where;
    return e && e->kind == DECL_EXTENSION && e->as.type_decl.ext_type &&
           e->as.type_decl.ext_type->kind == TYPE_NAMED && e->as.type_decl.ext_type->as.named.base;
}

static bool has_generic_ext_args(const AstType *t) {
    for (; t && t->kind == TYPE_NAMED; t = t->as.named.base) {
        if (t->as.named.generic_arg_count > 0) return true;
    }
    return false;
}

/* Placing a derived `init(from:)` directly in the nested type preserves visibility of outer nested types and any
 * type shadowing an outer name, as long as the extension adds no generic or actor constraints of its own. */
static bool decode_in_subject(const Work *w) {
    const AstDecl *e = w->out->where;
    return !w->encode && where_is_nested(w) && e->as.type_decl.where_clause.req_count == 0 &&
           !has_generic_ext_args(e->as.type_decl.ext_type) && !conformance_is_isolated(w);
}

/* The declaration of `encode(to encoder: any Encoder) throws` or `init(from decoder: any Decoder) throws`. */
static void add_member(const Work *w, const DsVec *body) {
    Arena *a = w->c->arena;
    AstDecl *d = ARENA_ALLOC(a, AstDecl);
    const AstDecl *type = w->s->decl;
    d->kind = w->encode ? DECL_FUNC : DECL_INIT;
    d->loc = w->loc;
    d->mods = MOD_THROWS;
    uint64_t access = w->s->access;
    if (access & MOD_OPEN) d->mods |= w->encode ? MOD_OPEN : MOD_PUBLIC;
    else if (access & MOD_PUBLIC) d->mods |= MOD_PUBLIC;
    else if (access & MOD_PACKAGE) d->mods |= MOD_PACKAGE;
    else if (access & (MOD_PRIVATE | MOD_FILEPRIVATE)) d->mods |= MOD_FILEPRIVATE;
    else d->mods |= access & MOD_INTERNAL;
    const AstAttr *usable = find_attr(type, "usableFromInline");
    if (usable) {
        d->attrs.items = ARENA_ALLOC(a, AstAttr);
        d->attrs.items[0] = *usable;
        d->attrs.count = 1;
    }
    if (!w->encode && type->kind == DECL_CLASS && !(type->mods & MOD_FINAL)) d->mods |= MOD_REQUIRED;
    if (conformance_is_nonisolated(w) || (has_global_actor(w, type) && !conformance_is_isolated(w))) {
        d->mods |= MOD_NONISOLATED;
    }
    AstParam *p = ARENA_ALLOC(a, AstParam);
    p->label = sv_from_cstr(w->encode ? "to" : "from");
    p->name = ds_id(sv_from_cstr(w->coder), w->loc);
    p->type = ds_unary_type(w->c, TYPE_EXISTENTIAL, standard_type(w, w->encode ? "Encoder" : "Decoder"), w->loc);
    d->as.func_decl.name = ds_id(sv_from_cstr(w->encode ? "encode" : "init"), w->loc);
    d->as.func_decl.params = p;
    d->as.func_decl.param_count = 1;
    d->as.func_decl.body = (AstStmt **)body->items;
    d->as.func_decl.body_count = body->count;
    d->as.func_decl.has_body = true;
    const char *req = w->encode ? "encode(to:)" : "init(from:)";
    if (decode_in_subject(w)) conf_add_member_in(w->c, w->out, w->s->decl, d, req);
    else conf_add_member(w->c, w->out, d, req);
}

/* `private enum <keys>: CodingKey { case a; case b }`, in the type itself */
static void add_keys_enum(const Work *w, StrView keys, const DsVec *coded) {
    Arena *a = w->c->arena;
    AstDecl *d = ARENA_ALLOC(a, AstDecl);
    d->kind = DECL_ENUM;
    d->loc = w->loc;
    d->mods = MOD_PRIVATE;
    d->as.type_decl.name = ds_id(keys, w->loc);
    d->as.type_decl.inherits = ARENA_ALLOC(a, AstType *);
    d->as.type_decl.inherits[0] = standard_type(w, "CodingKey");
    d->as.type_decl.inherit_count = 1;
    d->as.type_decl.members = ARENA_ALLOC_N(a, AstDecl *, coded->count + 1);
    d->as.type_decl.member_count = coded->count;
    for (uint32_t i = 0; i < coded->count; i++) {
        AstDecl *k = ARENA_ALLOC(a, AstDecl);
        k->kind = DECL_ENUM_CASE;
        k->loc = w->loc;
        k->as.enum_case.elems = ARENA_ALLOC(a, AstEnumCaseElem);
        k->as.enum_case.elems[0].name = plain_ident(((const Coded *)coded->items[i])->key, w->loc);
        k->as.enum_case.elem_count = 1;
        d->as.type_decl.members[i] = k;
    }
    conf_add_member_in(w->c, w->out, w->s->decl, d, NULL);
}

/* ---- Types of properties and associated values ---- */

static bool is_module(const AstType *t, const char *module) {
    return t->kind == TYPE_NAMED && !t->as.named.base && t->as.named.generic_arg_count == 0 &&
           sv_eq_cstr(t->as.named.name.name, module);
}

static bool is_standard_name(const AstType *t, const char *text) {
    return t->kind == TYPE_NAMED && sv_eq_cstr(t->as.named.name.name, text) &&
           (!t->as.named.base || is_module(t->as.named.base, "Swift"));
}

static ConfAnswer conforms(const Work *w, const AstType *t, const char *proto) {
    return w->facts->conforms ? w->facts->conforms(w->facts->ctx, w->out->where, t, proto) : CONF_UNKNOWN;
}

static ConfAnswer is_optional(const Work *w, const AstType *t, const AstType **wrapped) {
    if (!w->facts->is_optional) return CONF_UNKNOWN;
    ConfAnswer answer = w->facts->is_optional(w->facts->ctx, w->s->decl, w->out->where, t, wrapped);
    if (answer != CONF_UNKNOWN || w->out->where != w->s->decl) return answer;
    /* In a local type the declaration resolver may only know the enclosing scope.
     * A plain alias written alongside the field gives its payload in this scope. */
    for (uint32_t i = 0; i < w->nested.count && t && t->kind == TYPE_NAMED; ++i) {
        if (t->as.named.base || t->as.named.generic_arg_count) break;
        const NameSlot *slot = name_find(&w->nested, t->as.named.name.name);
        if (!slot || slot->unclear) break;
        const Nested *n = slot->value;
        if (n->home != w->s->decl || n->decl->kind != DECL_TYPEALIAS || n->decl->as.alias_decl.generics.param_count) break;
        t = n->decl->as.alias_decl.aliased_type;
        if (t && (t->kind == TYPE_OPTIONAL || t->kind == TYPE_IUO)) {
            *wrapped = t->as.unary.inner;
            return CONF_YES;
        }
    }
    return CONF_UNKNOWN;
}

/* Members of an extension of a nested type do not see nested types that its outer types declare,
 * though they do see standard-library types, top-level types, inner nested types, and generic parameters. */
static bool names_are_visible(const Work *w, const AstType *t) {
    switch (t->kind) {
        case TYPE_NAMED:
            for (uint32_t i = 0; i < t->as.named.generic_arg_count; i++) {
                if (!names_are_visible(w, t->as.named.generic_args[i])) return false;
            }
            if (t->as.named.base) return names_are_visible(w, t->as.named.base);
            if (is_module(t, "Swift") || name_find(&w->nested, t->as.named.name.name) ||
                name_find(&w->generics, t->as.named.name.name)) return true;
            if (name_find(&w->outer_types, t->as.named.name.name)) return false;
            return !w->outer_unclear || name_find(&w->outer_generics, t->as.named.name.name);
        case TYPE_OPTIONAL: case TYPE_IUO: case TYPE_ARRAY: return names_are_visible(w, t->as.unary.inner);
        case TYPE_DICT: return names_are_visible(w, t->as.dict.key) && names_are_visible(w, t->as.dict.value);
        default: return false;
    }
}

/* Fills in `type` and `optional`. An optional is encoded and decoded only if it is there. */
static bool note_type(const Work *w, Coded *k, const AstType *t, StrView what, SrcLoc loc) {
    if (!t) return refuse_name(w, loc, "the type of ", what, " is not known");
    switch (t->kind) {
        case TYPE_OPTIONAL:
        case TYPE_IUO:
            k->optional = true;
            k->type = t->as.unary.inner;
            break;
        case TYPE_ARRAY:
        case TYPE_DICT:
            k->type = t;
            break;
        case TYPE_NAMED:
            switch (is_optional(w, t, &k->type)) {
                case CONF_NO: k->type = t; break;
                case CONF_YES:
                    k->optional = true;
                    if (k->type || w->encode) break;
                    return refuse_name(w, loc, "what is in the optional ", what, " is not known by a name");
                case CONF_UNKNOWN:
                    return refuse_name(w, loc, "it is not known whether the type of ", what, " is an optional");
            }
            break;
        default:
            return refuse_name(w, loc, "the type of ", what, " cannot be encoded or decoded");
    }
    if (conforms(w, t, w->encode ? "Encodable" : "Decodable") == CONF_NO) {
        return refuse_name(w, loc, "the type of ", what, w->encode ? " is not Encodable" : " is not Decodable");
    }
    if (!w->encode && k->decoded && where_is_nested(w) && !decode_in_subject(w) && !names_are_visible(w, t)) {
        return refuse_name(w, loc, "the extension of a nested type may not see the type of ", what, "");
    }
    return true;
}

/* ---- Statements that encode and decode ---- */

static AstExpr *encode_value(const Work *w, const char *container, const Coded *k, AstExpr *value, StrView keys) {
    AstExpr *f = member(w, name(w, container), k->optional ? "encodeIfPresent" : "encode");
    return try_(w, call2(w, f, NULL, value, "forKey", key_of(w, keys, k->key)));
}

static AstExpr *decode_value(const Work *w, const char *container, const Coded *k, StrView keys) {
    AstExpr *f = member(w, name(w, container), k->optional ? "decodeIfPresent" : "decode");
    AstExpr *type = member(w, ds_type_expr(w->c, ds_clone_type(w->c, k->type), w->loc), "self");
    return call2(w, f, NULL, type, "forKey", key_of(w, keys, k->key));
}

/* `encoder.container(keyedBy: Keys.self)`, for a decoder with `try` */
static AstExpr *open_container(const Work *w, StrView keys) {
    AstExpr *f = member(w, name(w, w->coder), "container");
    AstExpr *call = ds_call1(w->c, f, "keyedBy", keys_type(w, keys), w->loc);
    return w->encode ? call : try_(w, call);
}

/* ---- Keys that are written in the source ---- */

/* The enum that `keys` names. False if it is refused; *out stays NULL if there is none, so that it is derived. */
static bool find_keys(const Work *w, StrView keys, const AstDecl **out) {
    *out = NULL;
    const NameSlot *s = name_find(&w->nested, keys);
    if (!s) return true;
    for (uint32_t steps = 0;; steps++) {
        const Nested *n = (const Nested *)s->value;
        SrcLoc loc = n->decl->loc;
        if (s->unclear) return refuse_name(w, loc, "", keys, " is declared twice or in a `#if`");
        const AstDecl *home = n->home;
        if (home->kind == DECL_EXTENSION && home != w->out->where && home->as.type_decl.where_clause.req_count > 0) {
            return refuse_name(w, loc, "", keys, " is in another extension with conditions");
        }
        if (n->decl->kind == DECL_ENUM) {
            *out = n->decl;
            return true;
        }
        const AstType *t = n->decl->kind == DECL_TYPEALIAS ? n->decl->as.alias_decl.aliased_type : NULL;
        if (!t) return refuse_name(w, loc, "", keys, " is no enum");
        bool plain = t->kind == TYPE_NAMED && !t->as.named.base && t->as.named.generic_arg_count == 0 &&
                     n->decl->as.alias_decl.generics.param_count == 0 && steps < w->nested.count;
        s = plain ? name_find(&w->nested, t->as.named.name.name) : NULL;
        if (!s) return refuse_name(w, loc, "it is not known which enum ", keys, " is");
    }
}

/* The cases of a written enum of keys, as AstEnumCaseElem. */
static bool read_keys(const Work *w, const AstDecl *e, DsVec *out) {
    StrView keys = e->as.type_decl.name.name;
    bool is_key = false;
    for (uint32_t i = 0; i < e->as.type_decl.inherit_count; i++) {
        is_key |= is_standard_name(e->as.type_decl.inherits[i], "CodingKey");
    }
    if (!is_key) return refuse_name(w, e->loc, "", keys, " does not state that it is a CodingKey");
    if (e->as.type_decl.generics.param_count > 0) return refuse_name(w, e->loc, "", keys, " is generic");
    for (uint32_t i = 0; i < e->as.type_decl.member_count; i++) {
        const AstDecl *d = e->as.type_decl.members[i];
        if (d->kind == DECL_IF_CONFIG) return refuse_name(w, d->loc, "", keys, " contains a `#if`");
        if (d->kind != DECL_ENUM_CASE) continue;
        if (d->attrs.count > 0) return refuse_name(w, d->loc, "a case of ", keys, " has an attribute");
        for (uint32_t k = 0; k < d->as.enum_case.elem_count; k++) {
            AstEnumCaseElem *el = &d->as.enum_case.elems[k];
            if (el->has_assoc_params) return refuse_name(w, d->loc, "a case of ", keys, " has associated values");
            ds_push(w->c, out, el);
        }
    }
    return true;
}

/* Puts `all` into the order of the written keys. What has no key is left out, and its key gets an empty name. */
static bool match_keys(const Work *w, const AstDecl *e, const DsVec *all, DsVec *out) {
    DsVec cases = {0};
    if (!read_keys(w, e, &cases)) return false;
    NameMap by_name = {0};
    for (uint32_t i = 0; i < all->count; i++) {
        Coded *k = (Coded *)all->items[i];
        name_add(w->c->arena, &by_name, k->key.name, k, false);
        k->key.name.len = 0;
    }
    for (uint32_t i = 0; i < cases.count; i++) {
        AstIdent id = ((const AstEnumCaseElem *)cases.items[i])->name;
        const NameSlot *s = name_find(&by_name, id.name);
        if (!s) return refuse_name(w, e->loc, "the key ", id.name, " matches nothing that is stored");
        Coded *k = (Coded *)s->value;
        if (k->key.name.len > 0) return refuse_name(w, e->loc, "the key ", id.name, " is declared twice");
        k->key = id;
        ds_push(w->c, out, k);
    }
    return true;
}

/* ---- Structs and classes ---- */

static const AstPattern *plain_pattern(const AstPattern *p) {
    while (p && p->kind == PAT_VALUE_BINDING) p = p->as.binding.inner;
    return p;
}

static bool has_plain_attrs(const Work *w, const AstAttrList *attrs) {
    const DsFacts *f = w->c->facts;
    for (uint32_t i = 0; i < attrs->count; i++) {
        if (!f->plain_attr || !f->plain_attr(f->ctx, &attrs->items[i])) return false;
    }
    return true;
}

/* `let (a, b) = pair()`: the bindings of the subject then do not show that there is an initial value. */
static bool has_tuple_pattern(const AstDecl *d) {
    for (uint32_t i = 0; i < d->as.var_decl.binding_count; i++) {
        const AstPattern *p = plain_pattern(d->as.var_decl.bindings[i].pattern);
        if (p && p->kind == PAT_TUPLE) return true;
    }
    return false;
}

static const AstType *binding_type(const Work *w, const AstPatternBinding *b) {
    if (b->type) return b->type;
    return w->facts->binding_type ? w->facts->binding_type(w->facts->ctx, w->s->decl, b) : NULL;
}

/* One Coded per stored property, in source order. The storage of a lazy property is not coded. */
static bool read_properties(const Work *w, DsVec *out) {
    const ConfSubject *s = w->s;
    Coded *all = ARENA_ALLOC_N(w->c->arena, Coded, s->stored_count + 1);
    const AstType *later = NULL;
    const AstDecl *last = NULL;
    bool tuple = false;
    /* From the end: in `var a, b: Int` the type of `a` is that of the next one. */
    for (uint32_t i = s->stored_count; i-- > 0;) {
        const AstPatternBinding *b = s->stored[i];
        const AstDecl *d = s->stored_decls[i];
        const AstPattern *p = plain_pattern(b->pattern);
        if (!p || p->kind != PAT_IDENT) return refuse(w, d->loc, "a stored property is declared by a pattern");
        StrView id = p->as.ident.name;
        if (id.len > 0 && id.ptr[0] == '$') {
            return refuse_name(w, d->loc, "", id, " is storage that another pass has made");
        }
        if (d != last) {
            if (!has_plain_attrs(w, &d->attrs)) {
                return refuse_name(w, d->loc, "", id, " may have a property wrapper or a macro");
            }
            tuple = has_tuple_pattern(d);
            later = NULL;
            last = d;
        }
        if (tuple && !b->init) return refuse_name(w, d->loc, "the initial value of ", id, " is not known");
        const AstType *t = b->type || b->init ? binding_type(w, b) : later;
        later = b->init ? NULL : t;
        if (sv_eq_cstr(id, "CodingKeys")) return refuse(w, d->loc, "a property has the name `CodingKeys`");
        Coded *k = &all[i];
        k->binding = b;
        k->decl = d;
        k->key = k->property = p->as.ident;
        k->type = t;
        k->decoded = !(d->kind == DECL_LET && b->init);
    }
    for (uint32_t i = 0; i < s->stored_count; i++) {
        if (!(all[i].decl->mods & MOD_LAZY)) ds_push(w->c, out, &all[i]);
    }
    return true;
}

/* Without a key, a property must get its value from its declaration. */
static bool has_default(const Coded *k) {
    if (k->binding->init) return true;
    return k->decl->kind == DECL_VAR && k->type && (k->type->kind == TYPE_OPTIONAL || k->type->kind == TYPE_IUO);
}

/* The member of a class with a global actor is not isolated, so it cannot read a variable of the class. */
static bool can_read(const Work *w, const Coded *k) {
    if (!w->encode || w->s->decl->kind != DECL_CLASS || k->decl->kind == DECL_LET) return true;
    if (k->decl->mods & MOD_NONISOLATED) return true;
    return !has_global_actor(w, w->s->decl) || conformance_is_isolated(w);
}

/* A superclass that is Encodable or Decodable itself passes this on, so that only the other half can be derived. The
 * derived keys then have a key `super` that matches nothing, which is not made here. */
static bool superclass_is_plain(const Work *w, bool keys_written) {
    const ConfSuperclass *super = &w->s->superclass;
    if (super->exists == CONF_NO) return true;
    if (super->exists == CONF_UNKNOWN) return refuse(w, w->loc, "it is not known whether the class has a superclass");
    if (!w->encode && super->init_throws == CONF_UNKNOWN) {
        return refuse(w, w->loc, "the `init()` of the superclass is not known");
    }
    if ((w->encode ? super->encodable : super->decodable) != CONF_NO) {
        return refuse(w, w->loc, "the superclass may have this conformance itself");
    }
    if (keys_written || (w->encode ? super->decodable : super->encodable) == CONF_NO) return true;
    return refuse(w, w->loc, "the superclass has the other half of Codable and the class has no written keys");
}

static bool derive_fields(const Work *w) {
    StrView keys = sv_from_cstr("CodingKeys");
    const AstDecl *written;
    DsVec all = {0}, coded = {0};
    if (!find_keys(w, keys, &written) || !read_properties(w, &all)) return false;
    if (!superclass_is_plain(w, written != NULL)) return false;
    if (written) {
        if (!match_keys(w, written, &all, &coded)) return false;
        for (uint32_t i = 0; i < all.count && !w->encode; i++) {
            const Coded *k = (const Coded *)all.items[i];
            if (k->key.name.len > 0 || has_default(k)) continue;
            return refuse_name(w, k->decl->loc, "", k->property.name, " has no key and no initial value");
        }
    } else {
        coded = all;
    }
    for (uint32_t i = 0; i < coded.count; i++) {
        Coded *k = (Coded *)coded.items[i];
        if (!w->encode && !k->decoded) continue;
        if (!can_read(w, k)) {
            return refuse_name(w, k->decl->loc, "", k->property.name, " is isolated to a global actor");
        }
        if (!note_type(w, k, k->type, k->property.name, w->loc)) return false;
    }
    if (!written) add_keys_enum(w, keys, &coded);

    DsVec body = {0};
    if (!w->encode) {
        for (uint32_t i = 0; i < all.count; i++) {
            const Coded *k = (const Coded *)all.items[i];
            if (!k->binding->init || !k->binding->init_is_moved) continue;
            if (k->key.name.len > 0 && k->decoded) continue;
            AstExpr *property = member_id(w, ds_self(w->c, w->loc), k->property);
            AstExpr *value = ds_clone_expr(w->c, k->binding->init);
            ds_push(w->c, &body, ds_expr_stmt(w->c, ds_assign(w->c, property, value, w->loc)));
        }
    }
    if (w->encode || coded.count > 0) push_let(w, &body, w->encode, w->container, open_container(w, keys));
    for (uint32_t i = 0; i < coded.count; i++) {
        const Coded *k = (const Coded *)coded.items[i];
        AstExpr *property = member_id(w, ds_self(w->c, w->loc), k->property);
        if (w->encode) {
            ds_push(w->c, &body, ds_expr_stmt(w->c, encode_value(w, w->container, k, property, keys)));
        } else if (k->decoded) {
            AstExpr *value = try_(w, decode_value(w, w->container, k, keys));
            ds_push(w->c, &body, ds_expr_stmt(w->c, ds_assign(w->c, property, value, w->loc)));
        }
    }
    /* Written, not left to the end of the init: there it would neither throw nor run where the superclass has another init. */
    if (!w->encode && w->s->superclass.exists == CONF_YES) {
        AstExpr *init = member(w, ds_expr(w->c, EXPR_SUPER, w->loc), "init");
        AstExpr *call = ds_call(w->c, init, NULL, NULL, 0, w->loc);
        ds_push(w->c, &body, ds_expr_stmt(w->c, w->s->superclass.init_throws == CONF_YES ? try_(w, call) : call));
    }
    add_member(w, &body);
    return true;
}

/* ---- Enums ---- */

typedef struct {
    const AstEnumCaseElem *elem;
    StrView keys;           /* name of the enum with the keys of its associated values */
    const AstDecl *written; /* that enum, if it is in the source */
    DsVec all;              /* Coded, one per associated value */
    DsVec coded;            /* the ones with a key, in the order of the values */
    Coded self;             /* the key of the case itself */
} CaseInfo;

static StrView numbered(const Work *w, const char *stem, uint32_t n) {
    char text[32];
    int len = snprintf(text, sizeof(text), "%s%" PRIu32, stem, n);
    return arena_copy_sv(w->c->arena, sv_make(text, (uint32_t)len));
}

/* The name of a case with a capital first letter, and `CodingKeys`. Letters outside of ASCII stay as they are. */
static bool case_keys_name(const Work *w, const AstIdent *id, StrView *out) {
    static const char k_end[] = "CodingKeys";
    if (id->name.len == 0) return refuse(w, id->loc, "a case has no name");
    char *text = (char *)arena_alloc(w->c->arena, id->name.len + sizeof(k_end), 1);
    memcpy(text, id->name.ptr, id->name.len);
    memcpy(text + id->name.len, k_end, sizeof(k_end));
    if (text[0] >= 'a' && text[0] <= 'z') text[0] = (char)(text[0] - 'a' + 'A');
    *out = sv_make(text, id->name.len + (uint32_t)sizeof(k_end) - 1);
    return true;
}

static StrView without_backticks(StrView s) {
    return s.len > 2 && s.ptr[0] == '`' ? sv_make(s.ptr + 1, s.len - 2) : s;
}

static bool read_values(const Work *w, CaseInfo *info) {
    const AstEnumCaseElem *el = info->elem;
    Coded *all = ARENA_ALLOC_N(w->c->arena, Coded, el->assoc_count + 1);
    NameMap seen = {0};
    for (uint32_t i = 0; i < el->assoc_count; i++) {
        const AstParam *p = &el->assoc_params[i];
        StrView label = without_backticks(p->label);
        Coded *k = &all[i];
        if (label.len == 0 || sv_eq_cstr(label, "_")) label = numbered(w, "_", i);
        if (name_find(&seen, label)) {
            return refuse_name(w, el->name.loc, "two values of a case have the key ", label, "");
        }
        name_add(w->c->arena, &seen, label, k, false);
        k->key = ds_id(label, w->loc);
        k->property = ds_id(numbered(w, "a", i), w->loc);
        k->otherwise = p->default_val;
        k->decoded = true;
        if (p->is_variadic || p->attrs.count > 0) {
            return refuse(w, el->name.loc, "an associated value has an attribute");
        }
        k->type = p->type;
        ds_push(w->c, &info->all, k);
    }
    return true;
}

static AstPattern *case_pattern(const Work *w, const CaseInfo *info) {
    AstPattern *p = ARENA_ALLOC(w->c->arena, AstPattern);
    p->kind = PAT_ENUM_CASE;
    p->loc = w->loc;
    p->as.enum_case.case_name = plain_ident(info->elem->name, w->loc);
    return p;
}

/* `(let a0, let a1)`; a value without a key gets `_`. */
static AstPattern *values_pattern(const Work *w, const CaseInfo *info) {
    AstPattern *p = ARENA_ALLOC(w->c->arena, AstPattern);
    p->kind = PAT_TUPLE;
    p->loc = w->loc;
    p->as.tuple.elem_count = info->all.count;
    p->as.tuple.elems = ARENA_ALLOC_N(w->c->arena, AstTuplePatElem, info->all.count);
    for (uint32_t i = 0; i < info->all.count; i++) {
        const Coded *k = (const Coded *)info->all.items[i];
        AstPattern *b = ARENA_ALLOC(w->c->arena, AstPattern);
        b->loc = w->loc;
        b->kind = PAT_WILDCARD;
        if (k->key.name.len > 0) {
            b->kind = PAT_VALUE_BINDING;
            b->as.binding.inner = ds_name_pattern(w->c, k->property.name, w->loc);
        }
        p->as.tuple.elems[i].pat = b;
    }
    return p;
}

static AstStmt *new_switch(const Work *w, AstExpr *subject, const DsVec *cases) {
    AstStmt *s = ds_stmt(w->c, STMT_SWITCH, w->loc);
    s->as.switch_stmt.subject = subject;
    s->as.switch_stmt.cases = ARENA_ALLOC_N(w->c->arena, AstSwitchCase, cases->count + 1);
    s->as.switch_stmt.case_count = cases->count;
    for (uint32_t i = 0; i < cases->count; i++) s->as.switch_stmt.cases[i] = *(const AstSwitchCase *)cases->items[i];
    return s;
}

static void add_case(const Work *w, DsVec *cases, AstPattern *pattern, const DsVec *body) {
    AstSwitchCase *sc = ARENA_ALLOC(w->c->arena, AstSwitchCase);
    sc->patterns = ARENA_ALLOC(w->c->arena, AstPattern *);
    sc->patterns[0] = pattern;
    sc->where_clauses = ARENA_ALLOC(w->c->arena, AstExpr *);
    sc->pattern_count = 1;
    sc->stmts = (AstStmt **)body->items;
    sc->stmt_count = body->count;
    sc->loc = w->loc;
    ds_push(w->c, cases, sc);
}

static AstExpr *open_nested(const Work *w, StrView keys, const CaseInfo *info) {
    AstExpr *call = call2(w, member(w, name(w, w->container), "nestedContainer"), "keyedBy", keys_type(w, info->keys),
                          "forKey", key_of(w, keys, info->self.key));
    return w->encode ? call : try_(w, call);
}

/* `throw Error.which(value, Error.Context(codingPath: container.codingPath, debugDescription: text, ...))` */
static AstStmt *throw_error(const Work *w, const char *error, const char *which, AstExpr *value, StrView text) {
    AstExpr *e = ds_expr(w->c, EXPR_STRING, w->loc);
    e->as.lit = text;
    const char *labels[3] = { "codingPath", "debugDescription", "underlyingError" };
    AstExpr *args[3] = { member(w, name(w, w->container), "codingPath"), e, ds_nil(w->c, w->loc) };
    AstExpr *context = ds_call(w->c, member(w, standard(w, error), "Context"), labels, args, 3, w->loc);
    AstStmt *s = ds_stmt(w->c, STMT_THROW, w->loc);
    s->as.expr = call2(w, member(w, standard(w, error), which), NULL, value, NULL, context);
    return s;
}

static AstStmt *throw_no_key(const Work *w, StrView name_) {
    static const char k_text[] = "\"Case '%.*s' cannot be encoded because it is not defined in CodingKeys.\"";
    size_t size = sizeof(k_text) + name_.len;
    char *text = (char *)arena_alloc(w->c->arena, size, 1);
    int len = snprintf(text, size, k_text, (int)name_.len, name_.ptr);
    return throw_error(w, "EncodingError", "invalidValue", ds_self(w->c, w->loc), sv_make(text, (uint32_t)len));
}

static AstStmt *encode_switch(const Work *w, StrView keys, const DsVec *infos) {
    DsVec cases = {0};
    for (uint32_t i = 0; i < infos->count; i++) {
        const CaseInfo *info = (const CaseInfo *)infos->items[i];
        DsVec body = {0};
        AstPattern *p = case_pattern(w, info);
        if (info->self.key.name.len == 0) {
            ds_push(w->c, &body, throw_no_key(w, info->elem->name.name));
            add_case(w, &cases, p, &body);
            continue;
        }
        if (info->coded.count > 0) p->as.enum_case.sub_pat = values_pattern(w, info);
        push_let(w, &body, true, w->nested_container, open_nested(w, keys, info));
        for (uint32_t k = 0; k < info->coded.count; k++) {
            const Coded *v = (const Coded *)info->coded.items[k];
            AstExpr *value = ds_ident(w->c, v->property.name, w->loc);
            ds_push(w->c, &body, ds_expr_stmt(w->c, encode_value(w, w->nested_container, v, value, info->keys)));
        }
        add_case(w, &cases, p, &body);
    }
    return new_switch(w, ds_self(w->c, w->loc), &cases);
}

/* `self = try Self.name(label: nestedContainer.decode(...))` */
static AstStmt *make_case(const Work *w, const CaseInfo *info) {
    AstExpr *value = case_of(w, sv_from_cstr("Self"), info->elem->name);
    if (info->all.count > 0) {
        AstExpr *call = ds_expr(w->c, EXPR_CALL, w->loc);
        call->as.call.callee = value;
        call->as.call.args = ARENA_ALLOC_N(w->c->arena, AstCallArg, info->all.count);
        for (uint32_t i = 0; i < info->all.count; i++) {
            const Coded *k = (const Coded *)info->all.items[i];
            if (k->key.name.len == 0) continue; /* the default value of the case applies */
            AstCallArg *a = &call->as.call.args[call->as.call.arg_count++];
            StrView label = info->elem->assoc_params[i].label;
            a->label = sv_eq_cstr(label, "_") ? sv_empty() : label;
            a->value = decode_value(w, w->nested_container, k, info->keys);
            a->loc = w->loc;
        }
        value = info->coded.count > 0 ? try_(w, call) : call;
    }
    return ds_expr_stmt(w->c, ds_assign(w->c, ds_self(w->c, w->loc), value, w->loc));
}

static AstStmt *decode_switch(const Work *w, StrView keys, const DsVec *infos) {
    DsVec cases = {0};
    for (uint32_t i = 0; i < infos->count; i++) {
        const CaseInfo *info = (const CaseInfo *)infos->items[i];
        DsVec body = {0};
        if (info->self.key.name.len == 0) continue; /* no key gives this case */
        push_let(w, &body, false, w->nested_container, open_nested(w, keys, info));
        ds_push(w->c, &body, make_case(w, info));
        add_case(w, &cases, case_pattern(w, info), &body);
    }
    return new_switch(w, name(w, w->only_key), &cases);
}

/* `var allKeys = ArraySlice(container.allKeys)` and
 * `guard let onlyKey = allKeys.popFirst(), allKeys.isEmpty else { throw DecodingError.typeMismatch(...) }` */
static void push_only_key(const Work *w, DsVec *body) {
    push_let(w, body, true, w->all_keys,
             ds_call1(w->c, standard(w, "ArraySlice"), NULL, member(w, name(w, w->container), "allKeys"), w->loc));

    AstStmt *guard = ds_stmt(w->c, STMT_GUARD, w->loc);
    AstCondition *conds = ARENA_ALLOC_N(w->c->arena, AstCondition, 2);
    conds[0].kind = COND_BINDING;
    conds[0].pattern = ds_name_pattern(w->c, sv_from_cstr(w->only_key), w->loc);
    conds[0].expr = ds_call(w->c, member(w, name(w, w->all_keys), "popFirst"), NULL, NULL, 0, w->loc);
    conds[0].loc = w->loc;
    conds[1].kind = COND_EXPR;
    conds[1].expr = member(w, name(w, w->all_keys), "isEmpty");
    conds[1].loc = w->loc;
    guard->as.if_stmt.conds = conds;
    guard->as.if_stmt.cond_count = 2;
    guard->as.if_stmt.else_body = ARENA_ALLOC(w->c->arena, AstStmt *);
    guard->as.if_stmt.else_body[0] =
        throw_error(w, "DecodingError", "typeMismatch", member(w, name(w, "Self"), "self"),
                    sv_from_cstr("\"Invalid number of keys found, expected one.\""));
    guard->as.if_stmt.else_count = 1;
    ds_push(w->c, body, guard);
}

static bool name_case_keys(const Work *w, CaseInfo *info, NameMap *names) {
    const AstIdent *id = &info->elem->name;
    if (!case_keys_name(w, id, &info->keys)) return false;
    if (name_find(names, info->keys)) {
        return refuse_name(w, id->loc, "two cases need an enum of keys with the name ", info->keys, "");
    }
    name_add(w->c->arena, names, info->keys, info, false);
    return true;
}

static bool read_case(const Work *w, CaseInfo *info) {
    const AstEnumCaseElem *el = info->elem;
    if (!read_values(w, info) || !find_keys(w, info->keys, &info->written)) return false;
    DsVec by_key = {0}; /* properties are coded in this order, associated values are not */
    if (info->written && !match_keys(w, info->written, &info->all, &by_key)) return false;
    for (uint32_t i = 0; i < info->all.count; i++) {
        Coded *k = (Coded *)info->all.items[i];
        if (k->key.name.len == 0) continue;
        if (!note_type(w, k, k->type, k->key.name, el->name.loc)) return false;
        ds_push(w->c, &info->coded, k);
    }
    bool left_out = false;
    for (uint32_t i = 0; i < info->all.count && !w->encode; i++) {
        const Coded *k = (const Coded *)info->all.items[i];
        StrView label = el->assoc_params[i].label;
        bool unlabeled = label.len == 0 || sv_eq_cstr(label, "_");
        if (k->key.name.len > 0) {
            if (unlabeled && left_out) {
                return refuse(w, el->name.loc, "a value without a key comes before one without a label");
            }
            continue;
        }
        left_out |= unlabeled;
        if (k->otherwise) continue;
        return refuse_name(w, el->name.loc, "a value of ", el->name.name, " has no key and no default value");
    }
    return true;
}

/* `@available` with a version changes nothing. What is derived for a case that is unavailable is different. */
static bool cases_are_plain(const Work *w) {
    const AstDecl *d = w->s->decl;
    for (uint32_t i = 0; i < d->as.type_decl.member_count; i++) {
        const AstDecl *m = d->as.type_decl.members[i];
        if (!m || m->kind != DECL_ENUM_CASE) continue;
        for (uint32_t k = 0; k < m->attrs.count; k++) {
            StrView aname = attr_name(&m->attrs.items[k]);
            if (!sv_eq_cstr(aname, "available") && !sv_eq_cstr(aname, "_spi") && !sv_eq_cstr(aname, "_documentation"))
                return refuse(w, m->loc, "a case has an attribute");
        }
        ConfExistence exists;
        if (!conf_case_existence(w->c, m, &exists)) return false;
        if (exists.gone) return refuse(w, m->loc, "a case is unavailable");
    }
    return true;
}

static bool derive_cases(const Work *w) {
    const ConfSubject *s = w->s;
    StrView keys = sv_from_cstr("CodingKeys");
    if (s->case_count == 0) return refuse(w, w->loc, "nothing can be derived for an enum without cases");
    const AstDecl *written;
    if (!cases_are_plain(w) || !find_keys(w, keys, &written)) return false;
    DsVec infos = {0}, all = {0}, coded = {0};
    NameMap names = {0};
    name_add(w->c->arena, &names, keys, &names, false);
    for (uint32_t i = 0; i < s->case_count; i++) {
        CaseInfo *info = ARENA_ALLOC(w->c->arena, CaseInfo);
        info->elem = s->cases[i];
        info->self.key = info->elem->name;
        if (sv_eq_cstr(info->elem->name.name, "Swift")) return refuse(w, w->loc, "a case hides the module `Swift`");
        if (!name_case_keys(w, info, &names)) return false;
        ds_push(w->c, &infos, info);
        ds_push(w->c, &all, &info->self);
    }
    if (written) {
        if (!match_keys(w, written, &all, &coded)) return false;
        if (coded.count == 0 && !w->encode) return refuse(w, written->loc, "no case has a key");
    }
    for (uint32_t i = 0; i < infos.count; i++) {
        CaseInfo *info = (CaseInfo *)infos.items[i];
        if (info->self.key.name.len > 0 && !read_case(w, info)) return false;
    }
    for (uint32_t i = 0; i < infos.count; i++) {
        const CaseInfo *info = (const CaseInfo *)infos.items[i];
        if (info->self.key.name.len > 0 && !info->written) add_keys_enum(w, info->keys, &info->all);
    }
    if (!written) add_keys_enum(w, keys, &all);

    DsVec body = {0};
    push_let(w, &body, w->encode, w->container, open_container(w, keys));
    if (!w->encode) push_only_key(w, &body);
    ds_push(w->c, &body, w->encode ? encode_switch(w, keys, &infos) : decode_switch(w, keys, &infos));
    add_member(w, &body);
    return true;
}

/* ---- Names in the derived body ---- */

static bool type_names(const AstType *t, StrView name);

static bool one_names(AstType *const *types, uint32_t count, StrView name) {
    for (uint32_t i = 0; i < count; i++) {
        if (type_names(types[i], name)) return true;
    }
    return false;
}

/* Does the type begin with this name somewhere, as `name.B` in `[name.B]`? */
static bool type_names(const AstType *t, StrView name) {
    if (!t) return false;
    switch (t->kind) {
        case TYPE_NAMED:
            if (one_names(t->as.named.generic_args, t->as.named.generic_arg_count, name)) return true;
            return t->as.named.base ? type_names(t->as.named.base, name) : sv_eq(t->as.named.name.name, name);
        case TYPE_DICT: return type_names(t->as.dict.key, name) || type_names(t->as.dict.value, name);
        case TYPE_INLINE_ARRAY: return type_names(t->as.inline_array.elem_type, name);
        case TYPE_TUPLE:
            for (uint32_t i = 0; i < t->as.tuple.elem_count; i++) {
                if (type_names(t->as.tuple.elems[i].type, name)) return true;
            }
            return false;
        case TYPE_FUNC:
            return one_names(t->as.func.params, t->as.func.param_count, name) || type_names(t->as.func.ret_type, name) ||
                   type_names(t->as.func.throws_type, name);
        case TYPE_COMPOSITION: return one_names(t->as.comp.types, t->as.comp.type_count, name);
        case TYPE_ATTRIBUTED: return type_names(t->as.attributed.inner, name);
        case TYPE_METATYPE: return type_names(t->as.metatype.base, name);
        case TYPE_OPTIONAL: case TYPE_IUO: case TYPE_ARRAY: case TYPE_OPAQUE: case TYPE_EXISTENTIAL: case TYPE_SUPPRESSED:
        case TYPE_PACK_EXPANSION: case TYPE_PACK_ELEMENT: return type_names(t->as.unary.inner, name);
        case TYPE_ERROR: case TYPE_SELF: case TYPE_ANY: return false;
    }
    return false;
}

static bool hides_a_type(const Work *w, StrView name) {
    const ConfSubject *s = w->s;
    for (uint32_t i = 0; i < s->stored_count; i++) {
        const AstPatternBinding *b = s->stored[i];
        if (type_names(b->type || !b->init ? b->type : binding_type(w, b), name)) return true;
    }
    for (uint32_t i = 0; i < s->case_count; i++) {
        for (uint32_t k = 0; k < s->cases[i]->assoc_count; k++) {
            if (type_names(s->cases[i]->assoc_params[k].type, name)) return true;
        }
    }
    return false;
}

/* The body names the types that it decodes, which a variable must not hide. */
static const char *free_name(const Work *w, const char *name) {
    while (!w->encode && hides_a_type(w, sv_from_cstr(name))) {
        const size_t len = strlen(name);
        char *longer = (char *)arena_alloc(w->c->arena, len + 2, 1);
        memcpy(longer, name, len);
        memcpy(longer + len, "_", 2);
        name = longer;
    }
    return name;
}

/* ---- Entry points ---- */

static bool derive(DsCtx *c, const ConfFacts *f, const ConfSubject *s, ConfDerived *out, bool encode) {
    Work w;
    if (!begin(&w, c, f, s, out, encode)) return false;
    AstDeclKind kind = s->decl->kind;
    if (kind != DECL_STRUCT && kind != DECL_CLASS && kind != DECL_ENUM) {
        return refuse(&w, w.loc, "only structs, classes and enums are supported");
    }
    if (!has_plain_attrs(&w, &s->decl->attrs)) return refuse(&w, w.loc, "an attribute of the type may add members");
    if (s->raw_type) return refuse(&w, w.loc, "it is not known how the raw type is coded");
    w.container = free_name(&w, "container");
    w.nested_container = free_name(&w, "nestedContainer");
    w.only_key = free_name(&w, "onlyKey");
    w.all_keys = free_name(&w, "allKeys");
    w.coder = free_name(&w, encode ? "encoder" : "decoder");
    if (kind == DECL_ENUM) return derive_cases(&w);
    if (kind == DECL_CLASS && !encode && !(s->decl->mods & MOD_FINAL) && out->where != s->decl) {
        return refuse(&w, w.loc, "a required initializer cannot be derived in an extension");
    }
    return derive_fields(&w);
}

bool conf_derive_encodable(DsCtx *c, const ConfFacts *f, const ConfSubject *s, ConfDerived *out) {
    return derive(c, f, s, out, true);
}

bool conf_derive_decodable(DsCtx *c, const ConfFacts *f, const ConfSubject *s, ConfDerived *out) {
    return derive(c, f, s, out, false);
}
