/* sdk_resolve_check.h: compares what sdk_resolve stored with what the stock compiler said:
 * the nominal types in each interface type, and each conformance. Included by the test. */
#ifndef SDK_RESOLVE_CHECK_H
#define SDK_RESOLVE_CHECK_H

#include "../sdk/sdk_build.h"
#include "../sdk/sdk_demangle.h"

/* A nominal type that the stock compiler names: "Outer.Inner" and its module. */
typedef struct Stock { StrView module; const char *path; } Stock;
typedef struct Stocks { Stock *items; uint32_t count, cap; bool has_self; } Stocks;

typedef struct Ids { uint32_t *items; uint32_t count, cap; } Ids;

typedef struct Kind { const char *text; uint32_t count; } Kind;

typedef struct Known {              /* the list of known differences */
    bool on;
    SdkMap rows;
    uint32_t *used, count, cap, fresh, shown;
    Kind *kinds;                    /* of rows that are only counted */
    uint32_t kind_count;
    Arena arena;
} Known;

typedef struct Compare {
    Known known;
    SdkBuild *b;
    FILE *out;                      /* one row for each disagreement */
    const SdkBuildGenerics *generics;   /* in force at the declaration at hand */
    uint32_t substituted, nested;
    Ids *may;                       /* types that the interface type at hand can name */
    uint32_t *stamp, now;           /* aliases being looked through */
    SdkDeclId swift_array, swift_dictionary, swift_optional, swift_inline_array;
    uint32_t types, unread, wrong_types, extra, missing;
    uint32_t params, wrong_params, fixed_params;
    uint32_t stated, wrong_conformances, absent, other_place, other_kind, surplus, unknown_protocol;
    bool wrong;                     /* see spoil */
    uint32_t spoil_count, spoiled;
    uint32_t from_superclass;
    uint32_t header_stated, header_absent, header_surplus;
} Compare;

static SdkDeclId top_type(const SdkBuild *b, const char *module, const char *name) {
    for (uint32_t i = 1; i < b->decl_count; i++) {
        const SdkBuildDecl *d = &b->decls[i];
        bool type = d->kind == DECL_STRUCT || d->kind == DECL_ENUM || d->kind == DECL_CLASS || d->kind == DECL_PROTOCOL;
        if (type && !d->parent && !strcmp(d->name, name) && !strcmp(b->modules[d->module].info.name, module)) return i;
    }
    return SDK_NONE;
}

static void ids_add(Ids *l, SdkDeclId id) {
    for (uint32_t i = 0; i < l->count; i++) if (l->items[i] == id) return;
    if (id) sdk_build_push(&l->items, &l->count, &l->cap, id);
}

static void type_ids(Compare *c, SdkDeclId self, const AstType *t, Ids *out);

static void types_ids(Compare *c, SdkDeclId self, AstType *const *t, uint32_t n, Ids *out) {
    for (uint32_t i = 0; i < n; i++) type_ids(c, self, t[i], out);
}

static SdkDeclId nominal_around(const SdkBuild *b, SdkDeclId id) {
    const SdkBuildDecl *d = &b->decls[id];
    return d->nominal ? d->nominal : SDK_NONE;
}

/* ---- What a requirement makes concrete ----
 * With `T == X` in force the stock compiler writes X for T, and the member types of X for those of T. */

enum { CHAIN = 16 };

/* `T.A.B` as names; an associated type without a base is one of Self. 0: another kind of type. */
static uint32_t chain_of(const SdkBuild *b, const AstType *t, StrView *out) {
    uint32_t n = 0;
    bool whole = false;
    for (; t && n < CHAIN - 1 && !whole; t = t->as.named.base) {
        if (t->kind == TYPE_SELF) { out[n++] = sv_from_cstr("Self"); whole = true; break; }
        if (t->kind != TYPE_NAMED) return 0;
        out[n++] = t->as.named.name.name;
        if (t->as.named.base) continue;
        SdkDeclId id = sdk_build_type(b, t);
        if (id && b->decls[id].kind == DECL_ASSOCIATEDTYPE) out[n++] = sv_from_cstr("Self");
        whole = true;
    }
    if (!whole) return 0;
    for (uint32_t i = 0; i < n / 2; i++) { StrView s = out[i]; out[i] = out[n - 1 - i]; out[n - 1 - i] = s; }
    return n;
}

static bool chains_equal(const StrView *a, uint32_t n, const StrView *b, uint32_t m) {
    if (n != m) return false;
    for (uint32_t i = 0; i < n; i++) if (!sv_eq(a[i], b[i])) return false;
    return true;
}

/* The type that a requirement gives to the chain, also one of a protocol that a part of it conforms to. */
static const AstType *required_type(const SdkBuild *b, const SdkBuildGenerics *g, const StrView *chain, uint32_t n, int depth) {
    StrView own[CHAIN + 1];
    for (uint32_t i = 0; g && i < g->requirement_count; i++) {
        const SdkRequirement *r = &g->requirements[i];
        if (r->kind != SDK_REQ_SAME_TYPE && r->kind != SDK_REQ_CONFORMS) continue;
        uint32_t m = chain_of(b, r->subject, own);
        if (!m) continue;
        if (r->kind == SDK_REQ_SAME_TYPE) {
            if (chains_equal(own, m, chain, n)) return r->other;
            continue;
        }
        if (!r->decl || depth > 8 || m >= n || !chains_equal(own, m, chain, m)) continue;
        own[0] = sv_from_cstr("Self");
        memcpy(own + 1, chain + m, (n - m) * sizeof(*own));
        const AstType *t = required_type(b, b->decls[r->decl].generics, own, n - m + 1, depth + 1);
        if (t) return t;
    }
    return NULL;
}

static bool decl_is_concrete(const SdkBuild *b, SdkDeclId id) {
    AstDeclKind k = b->decls[id].kind;
    return k == DECL_STRUCT || k == DECL_ENUM || k == DECL_CLASS || k == DECL_ACTOR;
}

static SdkDeclId member_type_of(const SdkBuild *b, SdkDeclId nominal, StrView name) {
    for (uint32_t i = 1; i < b->decl_count; i++) {
        const SdkBuildDecl *d = &b->decls[i];
        bool type = d->kind == DECL_STRUCT || d->kind == DECL_ENUM || d->kind == DECL_CLASS || d->kind == DECL_TYPEALIAS;
        if (type && d->nominal == nominal && d->ast && sv_eq_cstr(name, d->name)) return i;
    }
    return SDK_NONE;
}

static bool concrete_chain(Compare *c, SdkDeclId self, const StrView *chain, uint32_t n, int depth, Ids *out);
static bool member_ids(Compare *c, SdkDeclId base, StrView name, Ids *out);

/* The nominal type that the chain stands for. */
static SdkDeclId chain_nominal(Compare *c, SdkDeclId self, const StrView *chain, uint32_t n, int depth) {
    if (n == 1 && sv_eq_cstr(chain[0], "Self") && self && c->b->decls[self].kind != DECL_PROTOCOL) return self;
    const AstType *t = required_type(c->b, c->generics, chain, n, 0);
    if (t) {
        SdkDeclId id = sdk_build_type(c->b, t);
        return id && c->b->decls[id].kind != DECL_TYPEALIAS && c->b->decls[id].kind != DECL_ASSOCIATEDTYPE ? id : SDK_NONE;
    }
    if (n < 2) return SDK_NONE;
    Ids l = { 0 };
    SdkDeclId id = concrete_chain(c, self, chain, n, depth + 1, &l) && l.count ? l.items[0] : SDK_NONE;
    free(l.items);
    return id;
}

static bool concrete_chain(Compare *c, SdkDeclId self, const StrView *chain, uint32_t n, int depth, Ids *out) {
    if (!n || depth > 8) return false;
    const AstType *t = required_type(c->b, c->generics, chain, n, 0);
    if (t) { type_ids(c, self, t, out); return true; }
    if (n < 2) return false;
    return member_ids(c, chain_nominal(c, self, chain, n - 1, depth + 1), chain[n - 1], out);
}

/* The member type `name` of a nominal type. */
static bool member_ids(Compare *c, SdkDeclId base, StrView name, Ids *out) {
    SdkDeclId id = base ? member_type_of(c->b, base, name) : SDK_NONE;
    if (!id) return false;
    if (c->b->decls[id].kind != DECL_TYPEALIAS) { ids_add(out, id); return true; }
    if (c->stamp[id] == c->now) return true;
    c->stamp[id] = c->now;
    type_ids(c, base, c->b->decls[id].ast->as.alias_decl.aliased_type, out);
    c->stamp[id] = 0;
    return true;
}

/* The associated type that a concrete type has by default: `String.PartiallyGenerated` is String. */
static void default_ids(Compare *c, SdkDeclId base, SdkDeclId id, Ids *out) {
    const AstDecl *a = id && c->b->decls[id].kind == DECL_ASSOCIATEDTYPE ? c->b->decls[id].ast : NULL;
    if (base && a) type_ids(c, base, a->as.alias_decl.aliased_type, out);
}

/* Into `may`: in a typealias, and where only a part is concrete, the stock compiler keeps the name. */
static void concrete_ids(Compare *c, SdkDeclId self, const AstType *t, SdkDeclId id) {
    StrView chain[CHAIN + 1];
    if (c->nested > 4) return;                      /* `T.A == T.A.A` */
    uint32_t n = chain_of(c->b, t, chain), before = c->may->count;
    SdkDeclId base = t->as.named.base ? sdk_build_type(c->b, t->as.named.base) : SDK_NONE;
    c->nested++;
    if (base && decl_is_concrete(c->b, base)) {
        if (!member_ids(c, base, t->as.named.name.name, c->may)) default_ids(c, base, id, c->may);
    } else {
        concrete_chain(c, self, chain, n, 0, c->may);
    }
    c->substituted += c->may->count != before;
    c->nested--;
}

/* The type that Self is in the text of the alias `id`, written `T.Alias`. */
static SdkDeclId alias_self(Compare *c, SdkDeclId self, const AstType *t, SdkDeclId id) {
    StrView chain[CHAIN + 1];
    SdkDeclId around = nominal_around(c->b, id), base = SDK_NONE;
    if (!around || c->b->decls[around].kind != DECL_PROTOCOL || !t->as.named.base) return around;
    base = sdk_build_type(c->b, t->as.named.base);
    if (base && decl_is_concrete(c->b, base)) return base;
    uint32_t n = chain_of(c->b, t->as.named.base, chain);
    if (n) base = chain_nominal(c, self, chain, n, 0);
    return base ? base : around;
}

static void named_ids(Compare *c, SdkDeclId self, const AstType *t, Ids *out) {
    Ids *out_args = out;
    const SdkBuild *b = c->b;
    SdkDeclId id = sdk_build_type(b, t);
    if (id && b->decls[id].kind == DECL_TYPEALIAS) out_args = c->may;    /* `Array<T>.Index` is Int */
    if (id && b->decls[id].kind == DECL_TYPEALIAS) {
        if (c->stamp[id] == c->now) return;
        c->stamp[id] = c->now;
        type_ids(c, alias_self(c, self, t, id), b->decls[id].ast->as.alias_decl.aliased_type, out);
        c->stamp[id] = 0;
    } else if (id && b->decls[id].kind != DECL_ASSOCIATEDTYPE) {
        ids_add(out, id);
    } else {
        concrete_ids(c, self, t, id);
    }
    for (const AstType *p = t; p && p->kind == TYPE_NAMED; p = p->as.named.base)
        types_ids(c, self, p->as.named.generic_args, p->as.named.generic_arg_count, out_args);
}

/* Typealiases are looked through: the stock types have none either. */
static void type_ids(Compare *c, SdkDeclId self, const AstType *t, Ids *out) {
    if (!t) return;
    switch (t->kind) {
        case TYPE_NAMED: named_ids(c, self, t, out); break;
        case TYPE_OPTIONAL: case TYPE_IUO: ids_add(out, c->swift_optional); type_ids(c, self, t->as.unary.inner, out); break;
        case TYPE_ARRAY: ids_add(out, c->swift_array); type_ids(c, self, t->as.unary.inner, out); break;
        case TYPE_DICT:
            ids_add(out, c->swift_dictionary);
            type_ids(c, self, t->as.dict.key, out);
            type_ids(c, self, t->as.dict.value, out);
            break;
        case TYPE_INLINE_ARRAY: ids_add(out, c->swift_inline_array); type_ids(c, self, t->as.inline_array.elem_type, out); break;
        case TYPE_EXISTENTIAL: case TYPE_PACK_EXPANSION: case TYPE_PACK_ELEMENT:
            type_ids(c, self, t->as.unary.inner, out); break;
        case TYPE_TUPLE:
            for (uint32_t i = 0; i < t->as.tuple.elem_count; i++) type_ids(c, self, t->as.tuple.elems[i].type, out);
            break;
        case TYPE_FUNC:
            types_ids(c, self, t->as.func.params, t->as.func.param_count, out);
            type_ids(c, self, t->as.func.throws_type, out);
            type_ids(c, self, t->as.func.ret_type, out);
            break;
        case TYPE_COMPOSITION: types_ids(c, self, t->as.comp.types, t->as.comp.type_count, out); break;
        case TYPE_ATTRIBUTED: type_ids(c, self, t->as.attributed.inner, out); break;
        case TYPE_METATYPE: type_ids(c, self, t->as.metatype.base, out); break;
        case TYPE_SELF: if (self && c->b->decls[self].kind != DECL_PROTOCOL) ids_add(out, self); break;
        case TYPE_OPAQUE: case TYPE_SUPPRESSED: case TYPE_ANY: case TYPE_ERROR: break;
    }
}

static void where_ids(Compare *c, SdkDeclId self, const AstWhereClause *w, Ids *out) {
    for (uint32_t i = 0; i < w->req_count; i++) {
        type_ids(c, self, w->reqs[i].lhs, out);
        type_ids(c, self, w->reqs[i].rhs, out);
    }
}

static void generic_ids(Compare *c, SdkDeclId self, const AstGenericClause *g, Ids *out) {
    for (uint32_t i = 0; i < g->param_count; i++) type_ids(c, self, g->params[i].constraint, out);
}

/* The protocols of `some P` in a parameter are conditions, not part of the type. */
static void opaque_ids(Compare *c, SdkDeclId self, const AstType *t, Ids *out) {
    if (!t) return;
    if (t->kind == TYPE_OPAQUE) { type_ids(c, self, t->as.unary.inner, out); return; }
    if (t->kind == TYPE_ATTRIBUTED) opaque_ids(c, self, t->as.attributed.inner, out);
    if (t->kind == TYPE_OPTIONAL || t->kind == TYPE_ARRAY || t->kind == TYPE_IUO) opaque_ids(c, self, t->as.unary.inner, out);
    if (t->kind == TYPE_FUNC)
        for (uint32_t i = 0; i < t->as.func.param_count; i++) opaque_ids(c, self, t->as.func.params[i], out);
}

/* `sure`: types that the interface type must name. `may`: those that it can name. */
static bool decl_ids(Compare *c, SdkDeclId id, Ids *sure, Ids *may) {
    const SdkBuildDecl *d = &c->b->decls[id];
    const AstDecl *a = d->ast;
    SdkDeclId self = d->nominal;
    switch (d->kind) {
        case DECL_FUNC: case DECL_INIT: case DECL_SUBSCRIPT:
            for (uint32_t i = 0; i < a->as.func_decl.param_count; i++) {
                type_ids(c, self, a->as.func_decl.params[i].type, sure);
                opaque_ids(c, self, a->as.func_decl.params[i].type, may);
                if (a->as.func_decl.params[i].is_variadic) ids_add(sure, c->swift_array);
            }
            if (a->as.func_decl.failable.len) ids_add(may, c->swift_optional);
            type_ids(c, self, a->as.func_decl.throws_type, may);
            type_ids(c, self, a->as.func_decl.ret_type, sure);
            generic_ids(c, self, &a->as.func_decl.generics, may);
            where_ids(c, self, &a->as.func_decl.where_clause, may);
            break;
        case DECL_VAR: case DECL_LET: type_ids(c, self, a->as.var_decl.bindings[d->element].type, sure); break;
        case DECL_TYPEALIAS: type_ids(c, self, a->as.alias_decl.aliased_type, sure); break;
        case DECL_ENUM_CASE: {
            const AstEnumCaseElem *e = &a->as.enum_case.elems[d->element];
            for (uint32_t i = 0; i < e->assoc_count; i++) type_ids(c, self, e->assoc_params[i].type, sure);
            break;
        }
        default: return false;
    }
    for (SdkDeclId p = d->parent; p; p = c->b->decls[p].parent) {
        if (c->b->decls[p].kind != DECL_EXTENSION) ids_add(may, p);
        if (c->b->decls[p].ast) {
            generic_ids(c, self, &c->b->decls[p].ast->as.type_decl.generics, may);
            where_ids(c, self, &c->b->decls[p].ast->as.type_decl.where_clause, may);
        }
        for (SdkDeclId n = c->b->decls[p].nominal ? c->b->decls[p].nominal : p; n; n = c->b->decls[n].nominal) {
            ids_add(may, n);
            if (!c->b->decls[n].ast) continue;
            generic_ids(c, self, &c->b->decls[n].ast->as.type_decl.generics, may);
            where_ids(c, self, &c->b->decls[n].ast->as.type_decl.where_clause, may);
        }
    }
    return true;
}

static void id_path(const SdkBuild *b, SdkDeclId id, char *out, size_t cap) {
    if (b->decls[id].nominal) id_path(b, b->decls[id].nominal, out, cap);
    else out[0] = 0;
    size_t n = strlen(out);
    snprintf(out + n, cap - n, "%s%s", n ? "." : "", b->decls[id].name);
}

/* As id_path, with the name in the header for a type of a header. */
static void header_path(const SdkBuild *b, SdkDeclId id, char *out, size_t cap) {
    const SdkForeign *f = b->decls[id].foreign;
    if (f && f->c_name) { snprintf(out, cap, "%s", f->c_name); return; }     /* a header has no nested types */
    if (b->decls[id].nominal) header_path(b, b->decls[id].nominal, out, cap);
    else out[0] = 0;
    size_t n = strlen(out);
    snprintf(out + n, cap - n, "%s%s", n ? "." : "", b->decls[id].name);
}

static bool same_module(const SdkBuild *b, SdkDeclId id, StrView module) {
    while (b->decls[id].nominal) id = b->decls[id].nominal;
    const SdkBuildDecl *d = &b->decls[id];
    if (sv_starts_with_cstr(module, "__C")) return d->from_clang_text || d->foreign;
    if (sv_eq_cstr(module, b->modules[d->module].info.name) || sv_eq_cstr(module, b->modules[d->module].info.abi_name)) return true;
    for (uint32_t i = 0; d->ast && i < d->ast->attrs.count; i++) {
        StrView args = d->ast->attrs.items[i].raw_args;
        if (!sv_eq_cstr(d->ast->attrs.items[i].name, "_originallyDefinedIn")) continue;
        const char *q = memchr(args.ptr, '"', args.len);
        if (q && (size_t)(args.ptr + args.len - q) > module.len + 1 && !memcmp(q + 1, module.ptr, module.len)) return true;
    }
    return false;
}

/* The struct made for an error enum has the name of the enum: "CKErrorCode" is CKError, with CKError.Code. */
static bool is_error_of(const SdkBuild *b, SdkDeclId id, const char *c_name) {
    SdkDeclId code = member_type_of(b, id, sv_from_cstr("Code"));
    const SdkForeign *f = code ? b->decls[code].foreign : NULL;
    return f && f->c_name && !strcmp(f->c_name, c_name);
}

/* Is `id` the type that `t` names? A type of a header is named there as in the header. */
static bool same_type(const SdkBuild *b, SdkDeclId id, const Stock *t) {
    char ours[1024];
    if (!same_module(b, id, t->module)) return false;
    id_path(b, id, ours, sizeof(ours));
    if (!strcmp(ours, t->path)) return true;
    header_path(b, id, ours, sizeof(ours));
    if (!strcmp(ours, t->path)) return true;
    return sv_eq_cstr(t->module, "__C_Synthesized") && is_error_of(b, id, t->path);
}

static bool any_same(const SdkBuild *b, const Ids *l, const Stock *t) {
    for (uint32_t i = 0; i < l->count; i++) if (same_type(b, l->items[i], t)) return true;
    return false;
}

/* ---- Known differences ----
 * A file with one row for each: the cause, then the row as it is written here. */

static void known_open(Known *k, const char *path) {
    char line[8192];
    FILE *f = fopen(path, "r");
    if (!f) { perror(path); exit(2); }
    arena_init(&k->arena, 1u << 16);
    while (fgets(line, sizeof(line), f)) {
        size_t n = strcspn(line, "\n");
        const char *tab = memchr(line, '\t', n);
        if (line[0] == '#' || !n) continue;
        if (!tab || line[n] != '\n') { fprintf(stderr, "%s: a row without a cause, or too long\n", path); exit(2); }
        StrView key = arena_copy_sv(&k->arena, sv_make(tab + 1, (uint32_t)(line + n - tab - 1)));
        sdk_build_push(&k->used, &k->count, &k->cap, 0);
        sdk_map_put(&k->rows, key, k->count - 1);
    }
    k->on = true;
    k->shown = k->count ? 40 : UINT32_MAX;      /* an empty list: to make one */
    fclose(f);
}

/* These come in hundreds for one cause: the list has their number. */
static bool is_counted(const char *what) {
    return !strcmp(what, "not compared") || !strcmp(what, "header conformance only for us");
}

static void check_known(Known *k, const char *text) {
    uint32_t at;
    if (sdk_map_get(&k->rows, sv_from_cstr(text), &at)) { k->used[at] = 1; return; }
    if (k->fresh++ < k->shown) printf("NEW: %s\n", text);
}

static void known_row(Known *k, const char *what, const char *name, const char *text) {
    char kind[1024];
    uint32_t at;
    if (!k->on) return;
    if (!is_counted(what)) { check_known(k, text); return; }
    snprintf(kind, sizeof(kind), "%s\t%s", what, name);
    for (at = 0; at < k->kind_count && strcmp(k->kinds[at].text, kind); at++) {}
    if (at == k->kind_count) {
        k->kinds = realloc(k->kinds, ++k->kind_count * sizeof(*k->kinds));
        if (!k->kinds) exit(2);
        k->kinds[at] = (Kind){ arena_copy_cstr(&k->arena, kind), 0 };
    }
    k->kinds[at].count++;
}

static void check_counts(Known *k) {
    for (uint32_t i = 0; i < k->kind_count; i++) {
        char text[1200];
        snprintf(text, sizeof(text), "%s\t%u rows", k->kinds[i].text, k->kinds[i].count);
        check_known(k, text);
    }
}

static bool known_close(Known *k) {
    uint32_t gone = 0;
    if (!k->on) return true;
    check_counts(k);
    for (uint32_t i = 0; i < k->count; i++) gone += !k->used[i];
    printf("differences: %u known, %u new, %u of the list are gone (take them out)\n", k->count, k->fresh, gone);
    free(k->used);
    free(k->kinds);
    sdk_map_free(&k->rows);
    arena_free(&k->arena);
    return !k->fresh && !gone;
}

static void row(Compare *c, SdkDeclId id, const char *what, const char *name, const char *more) {
    const SdkBuildDecl *d = &c->b->decls[id];
    char path[1024] = "", text[8192];
    if (d->nominal) id_path(c->b, d->nominal, path, sizeof(path));
    snprintf(text, sizeof(text), "%s\t%s\t%s.%s\t%s\t%s", c->b->modules[d->module].info.name, what, path, d->full_name, name, more ? more : "");
    known_row(&c->known, what, name, text);
    fprintf(c->out, "%s\t%s\t%s.%s\t%s\t%s\n", c->b->modules[d->module].info.name, what, path, d->full_name, name, more ? more : "");
}

/* ---- Types of the stock compiler ---- */

/* Type parameters get names that no type has; "$" is also the mark for them below. */
static const char *any_name(const void *arena, uint32_t depth, uint32_t index) {
    char name[32];
    snprintf(name, sizeof(name), "$%u_%u", depth, index);
    return arena_copy_cstr((Arena *)(uintptr_t)arena, name);
}

/* Types with a short form are nominal types too. */
static bool stock_short(const AstType *t, Stock *out) {
    const char *name = t->kind == TYPE_ARRAY ? "Array" : t->kind == TYPE_DICT ? "Dictionary" : t->kind == TYPE_OPTIONAL ? "Optional" : NULL;
    if (name) *out = (Stock){ sv_from_cstr("Swift"), name };
    return name != NULL;
}

/* False for a type parameter and what is a member of one. */
static bool stock_named(Arena *a, const AstType *t, Stock *out) {
    if (stock_short(t, out)) return true;
    if (t->kind != TYPE_NAMED || !t->as.named.base) return false;
    const AstType *base = t->as.named.base;
    StrView name = t->as.named.name.name;
    if (base->kind == TYPE_NAMED && !base->as.named.base) {
        if (sv_starts_with_cstr(base->as.named.name.name, "$")) return false;
        *out = (Stock){ base->as.named.name.name, arena_copy_sv(a, name).ptr };
        return true;
    }
    if (!stock_named(a, base, out)) return false;
    size_t size = strlen(out->path) + name.len + 2;
    char *path = arena_alloc(a, size, 1);
    snprintf(path, size, "%s.%.*s", out->path, (int)name.len, name.ptr);
    out->path = path;
    return true;
}

static void add_stock(Stocks *l, Stock s) {
    if (l->count == l->cap) {
        l->cap = l->cap ? l->cap * 2 : 32;
        l->items = realloc(l->items, l->cap * sizeof(*l->items));
        if (!l->items) exit(2);
    }
    l->items[l->count++] = s;
}

/* No declarations: ours name nothing for them either. */
static bool is_built_in(const Stock *s) {
    return sv_eq_cstr(s->module, "Builtin") || (sv_eq_cstr(s->module, "Swift") && !strcmp(s->path, "AnyObject"));
}

static void stock_types(Arena *a, const AstType *t, Stocks *out);

/* The arguments of an outer type with a short form, as in `Optional<Int>.Publisher`. */
static void stock_inner(Arena *a, const AstType *t, Stocks *out) {
    if (t->kind == TYPE_OPTIONAL || t->kind == TYPE_ARRAY) stock_types(a, t->as.unary.inner, out);
    if (t->kind != TYPE_DICT) return;
    stock_types(a, t->as.dict.key, out);
    stock_types(a, t->as.dict.value, out);
}

static void stock_types(Arena *a, const AstType *t, Stocks *out) {
    if (!t) return;
    switch (t->kind) {
        case TYPE_SELF: out->has_self = true; break;
        case TYPE_NAMED: {
            Stock s;
            if (stock_named(a, t, &s) && !is_built_in(&s)) add_stock(out, s);
            const AstType *p = t;
            for (; p && p->kind == TYPE_NAMED; p = p->as.named.base)
                for (uint32_t i = 0; i < p->as.named.generic_arg_count; i++) stock_types(a, p->as.named.generic_args[i], out);
            if (p) stock_inner(a, p, out);
            break;
        }
        case TYPE_OPTIONAL: add_stock(out, (Stock){ sv_from_cstr("Swift"), "Optional" }); stock_types(a, t->as.unary.inner, out); break;
        case TYPE_ARRAY: add_stock(out, (Stock){ sv_from_cstr("Swift"), "Array" }); stock_types(a, t->as.unary.inner, out); break;
        case TYPE_DICT:
            add_stock(out, (Stock){ sv_from_cstr("Swift"), "Dictionary" });
            stock_types(a, t->as.dict.key, out);
            stock_types(a, t->as.dict.value, out);
            break;
        case TYPE_EXISTENTIAL: case TYPE_PACK_EXPANSION: case TYPE_PACK_ELEMENT: stock_types(a, t->as.unary.inner, out); break;
        case TYPE_TUPLE: for (uint32_t i = 0; i < t->as.tuple.elem_count; i++) stock_types(a, t->as.tuple.elems[i].type, out); break;
        case TYPE_FUNC:
            for (uint32_t i = 0; i < t->as.func.param_count; i++) stock_types(a, t->as.func.params[i], out);
            stock_types(a, t->as.func.throws_type, out);
            stock_types(a, t->as.func.ret_type, out);
            break;
        case TYPE_COMPOSITION: for (uint32_t i = 0; i < t->as.comp.type_count; i++) stock_types(a, t->as.comp.types[i], out); break;
        case TYPE_ATTRIBUTED: stock_types(a, t->as.attributed.inner, out); break;
        case TYPE_METATYPE: stock_types(a, t->as.metatype.base, out); break;
        default: break;
    }
}

/* ---- Parameters ---- */

static const AstType *bare(const AstType *t) {
    while (t->kind == TYPE_ATTRIBUTED) t = t->as.attributed.inner;
    return t;
}

/* What `nominal` of a parameter must be: also the only protocol of an existential, and of a metatype its type. */
static bool stock_nominal(Arena *a, const AstType *t, Stock *out) {
    t = bare(t);
    if (t->kind == TYPE_EXISTENTIAL) t = bare(t->as.unary.inner);
    if (t->kind == TYPE_METATYPE) t = bare(t->as.metatype.base);
    if (t->kind == TYPE_EXISTENTIAL) t = bare(t->as.unary.inner);
    if (t->kind == TYPE_COMPOSITION) {                    /* `AnyObject & P` */
        uint32_t found = 0;
        for (uint32_t i = 0; i < t->as.comp.type_count; i++) {
            Stock s;
            if (!stock_named(a, t->as.comp.types[i], &s) || is_built_in(&s)) continue;
            *out = s;
            found++;
        }
        return found == 1;
    }
    return stock_named(a, t, out);
}

static bool is_metatype(const AstType *t) {
    if (t->kind == TYPE_EXISTENTIAL) t = bare(t->as.unary.inner);
    return t->kind == TYPE_METATYPE;
}

static void compare_param(Compare *c, SdkDeclId id, const SdkParam *p, const AstType *t, Arena *scratch) {
    uint32_t optionals = 0;
    char ours[1024] = "";
    Stock s = { sv_empty(), "" };
    c->params++;
    t = bare(t);
    if (p->flags & SDK_PARAM_VARIADIC && t->kind == TYPE_ARRAY) t = bare(t->as.unary.inner);
    bool pack = t->kind == TYPE_PACK_EXPANSION;
    if (pack) t = bare(t->as.unary.inner);
    for (; t->kind == TYPE_OPTIONAL; optionals++) t = bare(t->as.unary.inner);
    bool named = stock_nominal(scratch, t, &s), open = p->flags & (SDK_PARAM_GENERIC | SDK_PARAM_SELF);
    if (named && open && !p->nominal) { c->fixed_params++; return; }    /* `where T == Int` */
    bool built_in = named && is_built_in(&s);
    bool existential = t->kind == TYPE_EXISTENTIAL || t->kind == TYPE_ANY || !strcmp(s.path, "AnyObject") ||
                       (t->kind == TYPE_METATYPE && t->as.metatype.base->kind == TYPE_ANY);
    if (built_in) named = false;
    bool same = named ? p->nominal && same_type(c->b, p->nominal, &s) : !p->nominal || open;
    if (pack != !!(p->flags & SDK_PARAM_PACK)) same = false;
    if (!open && is_metatype(t) != !!(p->flags & SDK_PARAM_METATYPE)) same = false;
    if (!open && existential != !!(p->flags & SDK_PARAM_EXISTENTIAL)) same = false;
    if (!open && (t->kind == TYPE_FUNC) != !!(p->flags & SDK_PARAM_FUNCTION)) same = false;
    if (same && (optionals == p->optionals || open)) return;
    c->wrong_params++;
    if (p->nominal) id_path(c->b, p->nominal, ours, sizeof(ours));
    char what[2200];
    snprintf(what, sizeof(what), "%s %u flags %x, stock %s %u kind %d", ours, p->optionals, p->flags, s.path, optionals, (int)t->kind);
    row(c, id, "parameter", what, c->b->decls[id].interface_type);
}

static void compare_signature(Compare *c, SdkDeclId id, const AstType *t, Arena *scratch) {
    const SdkBuildDecl *d = &c->b->decls[id];
    const SdkBuildSignature *s = d->signature;
    if (!s || (d->kind != DECL_FUNC && d->kind != DECL_INIT)) return;
    t = bare(t);
    if (d->nominal && t->kind == TYPE_FUNC) t = bare(t->as.func.ret_type);
    if (t->kind != TYPE_FUNC || t->as.func.param_count != s->param_count) {
        c->wrong_params++;
        row(c, id, "parameter", "another number of parameters", d->interface_type);
        return;
    }
    for (uint32_t i = 0; i < s->param_count; i++) compare_param(c, id, &s->params[i], t->as.func.params[i], scratch);
}

/* `--wrong`: one name in a hundred is changed, to see that the comparison finds it. */
static void spoil(Compare *c, Stocks *l) {
    if (!c->wrong || !l->count || ++c->spoil_count % 100) return;
    l->items[0].path = "NoSuchType";
    c->spoiled++;
}

static void compare_type(Compare *c, SdkDeclId id, Arena *scratch) {
    const SdkBuildDecl *d = &c->b->decls[id];
    if (!d->interface_type || !d->ast || d->from_clang_text) return;
    Ids sure = { 0 }, may = { 0 };
    c->now++;
    c->may = &may;
    c->generics = d->generics ? d->generics : d->parent ? c->b->decls[d->parent].generics : NULL;
    if (!decl_ids(c, id, &sure, &may)) return;
    const SdkParamNames names = { any_name, scratch, true };
    const char *why;
    const AstType *t = sdk_demangle_type(scratch, sv_from_cstr(d->interface_type), &names, &why);
    Stocks stock = { 0 };
    uint32_t bad = 0;
    char name[1024];
    if (!t) {
        c->unread++;
        row(c, id, "not compared", why, d->interface_type);
    } else {
        c->types++;
        stock_types(scratch, t, &stock);
        spoil(c, &stock);
        compare_signature(c, id, t, scratch);
    }
    for (uint32_t i = 0; i < stock.count; i++) {
        if (any_same(c->b, &sure, &stock.items[i]) || any_same(c->b, &may, &stock.items[i])) continue;
        row(c, id, "not found by us", stock.items[i].path, d->interface_type);
        c->missing++;
        bad++;
    }
    for (uint32_t i = 0; t && i < sure.count; i++) {
        bool found = false;
        for (uint32_t k = 0; k < stock.count && !found; k++) found = same_type(c->b, sure.items[i], &stock.items[k]);
        if (found || (stock.has_self && sure.items[i] == d->nominal)) continue;
        id_path(c->b, sure.items[i], name, sizeof(name));
        row(c, id, "only found by us", name, d->interface_type);
        c->extra++;
        bad++;
    }
    c->wrong_types += bad != 0;
    free(stock.items);
    free(sure.items);
    free(may.items);
}

/* ---- Conformances ---- */

static const SdkConformance *of_type(const SdkBuild *b, const uint32_t *first, SdkDeclId n, SdkDeclId p) {
    for (uint32_t i = first[n]; i < first[n + 1]; i++) if (b->conformances[i].protocol == p) return &b->conformances[i];
    return NULL;
}

static void compare_stated(Compare *c, const uint32_t *first, SdkDeclId id, StrView kind, StrView usr, const SdkMap *usrs, uint8_t *seen) {
    const SdkBuild *b = c->b;
    SdkDeclId n = b->decls[id].kind == DECL_EXTENSION ? b->decls[id].nominal : id;
    uint32_t p = 0;
    char name[1024], what[64];
    if (!n || sv_starts_with_cstr(kind, "inherited")) return;
    c->stated++;
    snprintf(name, sizeof(name), "%.*s", (int)usr.len, usr.ptr);
    if (!sdk_map_get(usrs, usr, &p)) { c->unknown_protocol++; row(c, id, "unknown protocol", name, NULL); return; }
    const SdkConformance *f = of_type(b, first, n, p);
    for (SdkDeclId up = b->decls[n].superclass; !f && up; up = b->decls[up].superclass)
        if (of_type(b, first, up, p)) { c->from_superclass++; return; }
    if (!f) { c->absent++; snprintf(what, sizeof(what), "no conformance, %.*s", (int)kind.len, kind.ptr); row(c, id, what, name, NULL); return; }
    seen[f - b->conformances] = 1;
    bool built_in = sv_starts_with_cstr(kind, "synthesized");
    if (f->decl != id && !built_in) { c->other_place++; row(c, id, "stated at another place", name, b->decls[f->decl].usr); }
    if (f->is_implied != sv_starts_with_cstr(kind, "implied")) { c->other_kind++; row(c, id, f->is_implied ? "implied for us" : "implied for the stock compiler", name, NULL); }
}

/* "s:SH", "s:s8SendableP", "s:10Foundation13CustomNSErrorP": for runs in which Swift declarations have no usr. */
static SdkDeclId protocol_of_usr(const SdkBuild *b, const SdkMap *usrs, StrView usr) {
    static const char *const letters[][2] = { { "s:SQ", "Equatable" }, { "s:SH", "Hashable" }, { "s:SY", "RawRepresentable" },
        { "s:SL", "Comparable" }, { "s:SE", "Encodable" }, { "s:Se", "Decodable" }, { "s:ST", "Sequence" }, { "s:Sl", "Collection" },
        { "s:SK", "BidirectionalCollection" }, { "s:Sk", "RandomAccessCollection" }, { "s:SM", "MutableCollection" } };
    uint32_t id = SDK_NONE, n = 0, used = 0;
    if (sdk_map_get(usrs, usr, &id)) return id;
    for (size_t i = 0; i < sizeof(letters) / sizeof(*letters); i++)
        if (sv_eq_cstr(usr, letters[i][0])) return top_type(b, "Swift", letters[i][1]);
    char text[512], module[256] = "Swift", name[256];
    snprintf(text, sizeof(text), "%.*s", (int)usr.len, usr.ptr);
    const char *p = text + 2;
    if (strncmp(text, "s:", 2)) return SDK_NONE;
    if (*p == 's') p++;
    else if (sscanf(p, "%u%n", &n, (int *)&used) == 1 && n < sizeof(module) && strlen(p + used) > n) {
        snprintf(module, sizeof(module), "%.*s", (int)n, p + used);
        p += used + n;
    }
    if (sscanf(p, "%u%n", &n, (int *)&used) != 1 || n >= sizeof(name) || strcmp(p + used + (strlen(p + used) < n ? 0 : n), "P")) return SDK_NONE;
    snprintf(name, sizeof(name), "%.*s", (int)n, p + used);
    return top_type(b, module, name);
}

/* Two modules can list the same header declaration. */
static bool same_protocol(const SdkBuild *b, SdkDeclId x, SdkDeclId y) {
    return x == y || (b->decls[x].usr && b->decls[y].usr && !strcmp(b->decls[x].usr, b->decls[y].usr));
}

/* The symbol graph lists for a type of a header all it conforms to, also what a superclass states. */
static void compare_header_type(Compare *c, const uint32_t *first, SdkDeclId id, const SdkMap *usrs) {
    const SdkBuild *b = c->b;
    Ids listed = { 0 };
    for (const char *s = b->decls[id].conformances; *s;) {
        size_t n = strcspn(s, " ");
        const char *colon = memchr(s, ':', n);
        SdkDeclId p = colon ? protocol_of_usr(b, usrs, sv_make(colon + 1, (uint32_t)(s + n - colon - 1))) : SDK_NONE;
        if (p) {
            sdk_build_push(&listed.items, &listed.count, &listed.cap, p);
            const SdkConformance *f = NULL;
            c->header_stated++;
            for (SdkDeclId t = id; t && !f; t = b->decls[t].superclass) f = of_type(b, first, t, p);
            if (!f) { c->header_absent++; row(c, id, "header conformance absent", b->decls[p].full_name, NULL); }
        } else {
            c->unknown_protocol++;
            row(c, id, "unknown protocol", s, NULL);
        }
        s += n + (s[n] == ' ');
    }
    for (uint32_t i = first[id]; i < first[id + 1]; i++) {
        bool found = false;
        for (uint32_t k = 0; k < listed.count && !found; k++) found = same_protocol(b, listed.items[k], b->conformances[i].protocol);
        if (found || b->conformances[i].decl != id) continue;
        c->header_surplus++;
        row(c, id, "header conformance only for us", b->decls[b->conformances[i].protocol].full_name, NULL);
    }
    free(listed.items);
}

static void compare_conformances(Compare *c) {
    const SdkBuild *b = c->b;
    SdkMap usrs = { 0 };
    uint32_t *first = calloc((size_t)b->decl_count + 2, sizeof(*first));
    uint8_t *seen = calloc((size_t)b->conformance_count + 1, 1), *listed = calloc(b->decl_count, 1);
    if (!first || !seen || !listed) exit(2);
    for (uint32_t i = 0; i < b->conformance_count; i++) first[b->conformances[i].nominal + 1]++;
    for (uint32_t i = 0; i <= b->decl_count; i++) first[i + 1] += first[i];
    for (uint32_t i = 1; i < b->decl_count; i++)
        if (b->decls[i].kind == DECL_PROTOCOL && b->decls[i].usr) sdk_map_put(&usrs, sv_from_cstr(b->decls[i].usr), i);
    for (uint32_t i = 1; i < b->decl_count; i++) {
        const char *s = b->decls[i].from_clang_text ? NULL : b->decls[i].conformances;
        listed[i] = s != NULL;
        if (b->decls[i].from_clang_text && b->decls[i].conformances) compare_header_type(c, first, i, &usrs);
        while (s && *s) {
            size_t n = strcspn(s, " ");
            const char *colon = memchr(s, ':', n), *plus = memchr(s, '+', n);
            if (colon) compare_stated(c, first, i, sv_make(s, (uint32_t)(colon - s)),
                                      sv_make(colon + 1, (uint32_t)((plus ? plus : s + n) - colon - 1)), &usrs, seen);
            s += n + (s[n] == ' ');
        }
    }
    for (uint32_t i = 0; i < b->conformance_count; i++) {
        const SdkConformance *f = &b->conformances[i];
        if (seen[i] || !listed[f->decl]) continue;
        c->surplus++;
        row(c, f->decl, "conformance only for us", b->decls[f->protocol].name, b->decls[f->nominal].name);
    }
    free(first);
    free(seen);
    free(listed);
    sdk_map_free(&usrs);
}

static bool compare_all(SdkBuild *b, FILE *out, bool wrong, const char *known) {
    Compare c = { .b = b, .out = out, .wrong = wrong };
    if (known) known_open(&c.known, known);
    c.stamp = calloc(b->decl_count, sizeof(uint32_t));
    if (!c.stamp) exit(2);
    c.swift_array = top_type(b, "Swift", "Array");
    c.swift_dictionary = top_type(b, "Swift", "Dictionary");
    c.swift_optional = top_type(b, "Swift", "Optional");
    c.swift_inline_array = top_type(b, "Swift", "InlineArray");
    Arena scratch;
    arena_init(&scratch, 1u << 20);
    for (uint32_t i = 1; i < b->decl_count; i++) {
        compare_type(&c, i, &scratch);
        arena_reset(&scratch);
    }
    compare_conformances(&c);
    printf("header conformances: %u in the symbol graph, %u absent for us, %u only for us\n", c.header_stated, c.header_absent, c.header_surplus);
    printf("%u types made concrete by a requirement before comparing\n", c.substituted);
    printf("types: %u compared, %u not compared, %u differ (%u names not found by us, %u only by us)\n",
           c.types, c.unread, c.wrong_types, c.missing, c.extra);
    printf("parameters: %u compared, %u differ, %u made concrete by a requirement\n", c.params, c.wrong_params, c.fixed_params);
    if (wrong) printf("%u names were changed on purpose\n", c.spoiled);
    printf("conformances: %u of the stock compiler, %u through a superclass, %u absent, %u at another place, %u of another kind, "
           "%u of unknown protocols; %u only for us\n", c.stated, c.from_superclass, c.absent, c.other_place, c.other_kind, c.unknown_protocol, c.surplus);
    arena_free(&scratch);
    free(c.stamp);
    return known_close(&c.known);
}

#endif /* SDK_RESOLVE_CHECK_H */
